"""
serial_comm.py — Hardware, parser serial e comunicação com os ESP32 (multi-porta + coletor)

Conecta em uma ou mais portas. Cada nó cabeado também age como COLETOR:
recebe a telemetria dos vizinhos pela malha (ESP-NOW) e a reimprime na
serial como linhas [RLY...]. Por isso o estado é guardado POR node_id
(não por porta): linhas diretas vão para o nó dono da porta; linhas [RLY]
vão para o nó indicado no campo node=. Assim, com A e D cabeados, os 4
nós aparecem no dashboard mesmo com B e C só na energia.
"""

import streamlit as st
import serial
import serial.tools.list_ports
import re
import time
from collections import deque

# ─── Mapa de nós ──────────────────────────────────────────────────────────────
NODE_NAMES = {
    "77A6AC": "Nó A",
    "755EC0": "Nó B",
    "5A50FC": "Nó C",
    "D081E4": "Nó D",
}

NODE_ID_BY_LETTER = {
    "A": "77A6AC",
    "B": "755EC0",
    "C": "5A50FC",
    "D": "D081E4",
}

# Posições dos nós no SVG de topologia (layout em diamante)
NODE_LIST = [
    {"id": "77A6AC", "name": "Nó A", "x": 110, "y": 115},
    {"id": "755EC0", "name": "Nó B", "x": 410, "y": 55},
    {"id": "5A50FC", "name": "Nó C", "x": 410, "y": 175},
    {"id": "D081E4", "name": "Nó D", "x": 710, "y": 115},
]

BAUD = 115200
LIVE_WINDOW_S = 10.0    # nó considerado online se visto nos últimos 10s


def digits(node_id: str) -> str:
    if not node_id:
        return ""
    return node_id.upper().lstrip("0X")


def node_name(node_id: str) -> str:
    return NODE_NAMES.get(digits(node_id), node_id or "?")


# ─── Estado por nó ──────────────────────────────────────────────────────────────

def blank_node_state() -> dict:
    return {
        "node_id": None, "mac": None, "filter_on": None,
        "neighbors": [], "topo_events": deque(maxlen=16),
        "flow_version": None, "flow_entries": None, "flow_rows": [],
        "rx_count": None, "heap_free": None,
        "recovery": False,
        "last_forward": None, "drops": 0,
        "mas_decisions": [], "mas_log_count": None,
        "raw_log": deque(maxlen=120),
        "rules_installed": 0, "consensus_count": 0,
        "last_seen": 0.0,
        # buffers do parser (linhas diretas)
        "_telem_nbr_buf": [],
        "_in_topo": False, "_topo_buf": [], "_in_log": False,
        "_in_flowstats": False, "_flow_buf": [],
        "_in_maslog": False, "_maslog_buf": [],
        "_seen_flow_ids": set(),
    }


def init_state():
    defaults = {
        # Portas: port -> {"ser", "own_id", "last_stats", "last_nodeinfo", "request_stats_at"}
        "conns": {},
        # Nós conhecidos: node_id(digits) -> node_state  (diretos + relados)
        "nodes": {},
        "dark_mode": False,
        "active_ce": None,
        "last_action": "",
        "ce1_streaming": False, "ce1_last_send": 0.0,
        "highlight_nodes": [], "highlight_until": 0.0,
        "packet_anim_start": 0.0, "packet_anim_path": [],
        "raw_all": deque(maxlen=400),
    }
    for k, v in defaults.items():
        if k not in st.session_state:
            st.session_state[k] = v


def _get_node(nid_digits: str) -> dict:
    nodes = st.session_state["nodes"]
    if nid_digits not in nodes:
        ns = blank_node_state()
        ns["node_id"] = "0x" + nid_digits
        nodes[nid_digits] = ns
    return nodes[nid_digits]


# ─── Acesso (usado pela UI) ──────────────────────────────────────────────────────

def connected_states() -> list[dict]:
    """Todos os nós conhecidos (cabeados + relados via coletor)."""
    return list(st.session_state["nodes"].values())


def state_for_node(node_digits: str) -> dict | None:
    return st.session_state["nodes"].get(digits(node_digits))


def node_is_live(s: dict | None) -> bool:
    return bool(s) and (time.time() - s.get("last_seen", 0.0)) < LIVE_WINDOW_S


def is_any_connected() -> bool:
    return len(st.session_state["conns"]) > 0


# ─── Parser ──────────────────────────────────────────────────────────────────────

def parse_line(conn: dict, line: str):
    st.session_state["raw_all"].append(line)

    # ── Linhas reladas pelo coletor (telemetria de outro nó) ──────────────────
    if line.startswith("[RLY"):
        m = re.search(r"node=0x([0-9A-Fa-f]+)", line)
        if not m:
            return
        s = _get_node(digits(m.group(1)))
        s["last_seen"] = time.time()
        s["raw_log"].append(line)

        if line.startswith("[RLY] "):
            mm = re.search(r"fv=(\d+)\s+filter=(\d+)\s+nbr=(\d+)\s+rx=(\d+)"
                           r"\s+heap=(\d+)\s+ft=(\d+)\s+mas=(\d+)", line)
            if mm:
                s["flow_version"] = int(mm.group(1))
                s["filter_on"]    = bool(int(mm.group(2)))
                s["rx_count"]     = int(mm.group(4))
                s["heap_free"]    = int(mm.group(5))
                s["mas_log_count"] = int(mm.group(7))
                s["neighbors"] = []   # recomeça acumulação deste ciclo
                s["flow_rows"] = []
            return
        if line.startswith("[RLYNBR]"):
            mm = re.search(r"id=0x([0-9A-Fa-f]+)\s+hops=(\d+)", line)
            if mm:
                nid = mm.group(1).upper()
                s["neighbors"].append({
                    "node_id": "0x" + nid, "mac": "",
                    "hops": int(mm.group(2)), "age_s": 0, "name": node_name(nid),
                })
            return
        if line.startswith("[RLYFT]"):
            mm = re.search(r"dst=0x([0-9A-Fa-f]+)\s+act=(\w+)\s+nh=0x([0-9A-Fa-f]+)"
                           r"\s+prio=(\d+)\s+pkts=(\d+)", line)
            if mm:
                s["flow_rows"].append({
                    "idx": len(s["flow_rows"]), "flow_id": "0x0",
                    "dst": "0x" + mm.group(1).upper(), "action": mm.group(2),
                    "next_hop": "0x" + mm.group(3).upper(),
                    "pri": int(mm.group(4)), "pkts": int(mm.group(5)), "bytes": 0,
                })
            return
        if line.startswith("[RLYMAS]"):
            mm = re.search(r"dec=(\d+)\s+action=(\S+)\s+param=(-?\d+)\s+quorum=(\d+)", line)
            if mm:
                s["mas_decisions"] = [{
                    "idx": 0, "dec_id": int(mm.group(1)), "prop": "0x0",
                    "action": mm.group(2), "param": int(mm.group(3)),
                    "quorum": int(mm.group(4)),
                }]
            return
        return

    # ── Linhas diretas: pertencem ao nó dono desta porta ──────────────────────
    if line.startswith("[TELEM]"):
        m = re.search(r"\[TELEM\]\s+(0x[0-9A-Fa-f]+)", line)
        if m:
            conn["own_id"] = digits(m.group(1))
    if conn.get("own_id") is None:
        # Bootstrap alternativo do dono da porta (resposta do node_info),
        # caso o [TELEM] esteja soterrado sob tráfego intenso de ENTREGA.
        m = re.search(r"Node ID:\s*(0x[0-9A-Fa-f]+)", line)
        if m:
            conn["own_id"] = digits(m.group(1))
    own = conn.get("own_id")
    if not own:
        return
    s = _get_node(own)
    s["last_seen"] = time.time()
    s["raw_log"].append(line)
    _parse_direct(s, line)


def _parse_direct(s: dict, line: str):
    if line.startswith("[TELEM]"):
        m = re.search(r"\[TELEM\]\s+(0x[0-9A-Fa-f]+)\s+nbr=(\d+)\s+fv=(\d+)\s+filter=(\d+)", line)
        if m:
            s["node_id"]        = m.group(1).upper()
            s["flow_version"]   = int(m.group(3))
            s["filter_on"]      = bool(int(m.group(4)))
            s["_telem_nbr_buf"] = []
        return

    if line.startswith("[NBR]"):
        m = re.search(
            r"\[NBR\]\s+(0x[0-9A-Fa-f]+)\s+([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})"
            r"\s+hops=(\d+)\s+age=(\d+)", line)
        if m:
            nid = m.group(1).upper()
            s["_telem_nbr_buf"].append({
                "node_id": nid, "mac": m.group(2).upper(),
                "hops": int(m.group(3)), "age_s": int(m.group(4)),
                "name": node_name(nid),
            })
        return

    if line.startswith("[EVT]"):
        m = re.search(
            r"\[EVT\]\s+(CONECTADO|DESCONECTADO)\s+(0x[0-9A-Fa-f]+)"
            r"\s+([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})\s+boot=(\d+)\s+ago=(\d+)", line)
        if m:
            nid = m.group(2).upper()
            ev = {
                "boot_s": int(m.group(4)), "type": m.group(1),
                "node_id": nid, "mac": m.group(3).upper(),
                "ago_s": int(m.group(5)), "name": node_name(nid),
            }
            if not any(e["boot_s"] == ev["boot_s"] and e["node_id"] == ev["node_id"]
                       for e in s["topo_events"]):
                s["topo_events"].appendleft(ev)
        return

    if line.startswith("[STAT]"):
        m = re.search(r"rx=(\d+)\s+heap=(\d+)", line)
        if m:
            s["rx_count"]  = int(m.group(1))
            s["heap_free"] = int(m.group(2))
            seen, unique = set(), []
            for n in s["_telem_nbr_buf"]:
                if n["node_id"] not in seen:
                    seen.add(n["node_id"]); unique.append(n)
            s["neighbors"] = unique
        return

    m = re.match(r"[IEWV] \(\s*\d+\)\s+\w+:\s+(.*)", line)
    msg = m.group(1) if m else line

    m2 = re.search(r"FORWARD dst=(0x[0-9A-Fa-f]+) via (0x[0-9A-Fa-f]+)", msg)
    if m2:
        s["last_forward"] = {"dst": m2.group(1).upper(), "via": m2.group(2).upper(),
                             "ts": time.time()}
        return
    if "FORWARD descartado" in msg:
        s["drops"] += 1
        return

    if "=== MAS Decision Log" in msg:
        s["_in_maslog"] = True; s["_maslog_buf"] = []
        mm = re.search(r"\((\d+) entradas\)", msg)
        if mm: s["mas_log_count"] = int(mm.group(1))
        return
    if s["_in_maslog"]:
        m2 = re.search(
            r"\[(\d+)\]\s+dec_id=(\d+)\s+prop=(0x[0-9A-Fa-f]+)\s+action=(\S+)"
            r"\s+param=(-?\d+)\s+quorum=(\d+)", msg)
        if m2:
            s["_maslog_buf"].append({
                "idx": int(m2.group(1)), "dec_id": int(m2.group(2)),
                "prop": m2.group(3).upper(), "action": m2.group(4),
                "param": int(m2.group(5)), "quorum": int(m2.group(6)),
            })
            return
        if "==============" in msg:
            s["mas_decisions"] = s["_maslog_buf"][:]
            s["_in_maslog"] = False
            return

    if "=== Flow Table Stats ===" in msg:
        s["_in_flowstats"] = True; s["_flow_buf"] = []; return
    if s["_in_flowstats"]:
        m2 = re.search(
            r"\[(\d+)\]\s+ID:(0x[0-9A-Fa-f]+)"
            r"(?:\s+DST:(0x[0-9A-Fa-f]+))?(?:\s+ACT:(\w+))?(?:\s+NH:(0x[0-9A-Fa-f]+))?"
            r"\s+Pri:(\d+)\s+Pkts:(\d+)\s+Bytes:(\d+)", msg)
        if m2:
            s["_flow_buf"].append({
                "idx": int(m2.group(1)), "flow_id": m2.group(2).upper(),
                "dst": m2.group(3).upper() if m2.group(3) else None,
                "action": m2.group(4),
                "next_hop": m2.group(5).upper() if m2.group(5) else None,
                "pri": int(m2.group(6)), "pkts": int(m2.group(7)), "bytes": int(m2.group(8)),
            })
            return
        m2 = re.search(r"Entries:\s*(\d+)/(\d+)", msg)
        if m2:
            count = min(int(m2.group(1)), int(m2.group(2)))
            s["flow_entries"] = f"{count}/{m2.group(2)}"; return
        m2 = re.search(r"^Version:\s*(\d+)", msg)
        if m2:
            s["flow_version"] = int(m2.group(1)); return
        s["flow_rows"] = s["_flow_buf"][:]
        s["_in_flowstats"] = False

    if "=== TABELA DE TOPOLOGIA ===" in msg:
        s["_in_topo"] = True; s["_topo_buf"] = []; s["_in_log"] = False; return
    if s["_in_topo"]:
        m2 = re.search(r"No local\s*:\s*(0x[0-9A-Fa-f]+)\s+MAC:\s*([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})", msg)
        if m2: s["node_id"] = m2.group(1).upper(); s["mac"] = m2.group(2).upper()
        if "Filtro   : ON"  in msg: s["filter_on"] = True
        if "Filtro   : OFF" in msg: s["filter_on"] = False
        m2 = re.search(
            r"\[ATIVO\]\s+(0x[0-9A-Fa-f]+)\s+([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})"
            r"\s+hops=(\d+)\s+beacon há (\d+)s", msg)
        if m2:
            nid = m2.group(1).upper()
            s["_topo_buf"].append({
                "node_id": nid, "mac": m2.group(2).upper(),
                "hops": int(m2.group(3)), "age_s": int(m2.group(4)),
                "name": node_name(nid),
            })
        if "Log de eventos" in msg: s["_in_log"] = True
        if s["_in_log"]:
            m2 = re.search(
                r"\[T\+\s*(\d+)s\]\s+(CONECTADO|DESCONECTADO)\s+(0x[0-9A-Fa-f]+)"
                r"\s+([0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5})\s+\((\d+)s atras\)", msg)
            if m2:
                nid = m2.group(3).upper()
                ev = {
                    "boot_s": int(m2.group(1)), "type": m2.group(2),
                    "node_id": nid, "mac": m2.group(4).upper(),
                    "ago_s": int(m2.group(5)), "name": node_name(nid),
                }
                if not any(e["boot_s"] == ev["boot_s"] and e["node_id"] == ev["node_id"]
                           for e in s["topo_events"]):
                    s["topo_events"].appendleft(ev)
        if "===========================" in msg:
            s["neighbors"] = s["_topo_buf"][:]
            s["_in_topo"] = False; s["_in_log"] = False
        return

    m = re.search(r"Node ID:\s*(0x[0-9A-Fa-f]+)", msg)
    if m: s["node_id"] = m.group(1).upper()
    m = re.search(r"Heap livre:\s*(\d+)", msg)
    if m: s["heap_free"] = int(m.group(1))
    m = re.search(r"(?:Flow Table Version|Version):\s*(\d+)", msg)
    if m: s["flow_version"] = int(m.group(1))

    if "Mudança aplicada via consenso" in msg:
        m_fid = re.search(r"flow_id=(0x[0-9A-Fa-f]+)", msg)
        if m_fid:
            fid = m_fid.group(1).upper()
            if fid not in s["_seen_flow_ids"]:
                s["_seen_flow_ids"].add(fid)
                s["rules_installed"] += 1
                s["consensus_count"] += 1

    if "ENTREGA LOCAL" in msg:
        m = re.search(r"#(\d+)", msg)
        if m: s["rx_count"] = int(m.group(1))

    if "Nó ISOLADO"            in msg: s["recovery"] = True;  s["neighbors"] = []
    if "Recuperação concluída" in msg: s["recovery"] = False
    if "modo degradado"        in msg: s["recovery"] = False


# ─── Leitura serial e polling (por porta) ─────────────────────────────────────────

def read_serial():
    now = time.time()
    dead = []
    for port, conn in st.session_state["conns"].items():
        ser = conn["ser"]
        if ser is None or not ser.is_open:
            dead.append(port); continue
        try:
            while ser.in_waiting > 0:
                line = ser.readline().decode("utf-8", errors="ignore").strip()
                if line:
                    parse_line(conn, line)
        except Exception as e:
            st.session_state["raw_all"].append(f"[ERRO {port}] {e}")
            dead.append(port); continue
        # Nó cabeado cujo USB está vivo conta como online, mesmo que sua
        # telemetria atrase sob tráfego pesado (evita "D offline" espúrio).
        own = conn.get("own_id")
        if own:
            n = st.session_state["nodes"].get(own)
            if n:
                n["last_seen"] = now
        try:
            if now - conn["last_stats"] > 8.0:
                ser.write(b"\nstats\n"); conn["last_stats"] = now
            if conn["request_stats_at"] > 0 and now >= conn["request_stats_at"]:
                ser.write(b"\nstats\n"); conn["request_stats_at"] = 0.0
            if now - conn["last_nodeinfo"] > 15.0:
                ser.write(b"\nnode_info\n"); conn["last_nodeinfo"] = now
        except Exception:
            pass
    for port in dead:
        _close_port(port)


# ─── Conexão ─────────────────────────────────────────────────────────────────────

def connect_port(port: str) -> bool:
    if port in st.session_state["conns"]:
        return True
    try:
        ser = serial.Serial(port, BAUD, timeout=0.1)
        try:
            ser.setDTR(False); ser.setRTS(True); time.sleep(0.12)
            ser.setRTS(False); time.sleep(0.2)
            ser.reset_input_buffer()
        except Exception:
            pass
        st.session_state["conns"][port] = {
            "ser": ser, "own_id": None,
            "last_stats": 0.0, "last_nodeinfo": 0.0, "request_stats_at": 0.0,
        }
        ser.write(b"\nnode_info\n"); ser.write(b"\nstats\n")
        return True
    except Exception as e:
        st.session_state["last_action"] = f"Falha ao abrir {port}: {e}"
        return False


def connect_all() -> int:
    return sum(1 for p in available_ports() if connect_port(p))


def _close_port(port: str):
    conn = st.session_state["conns"].pop(port, None)
    if conn:
        try:
            if conn["ser"]: conn["ser"].close()
        except Exception:
            pass


def disconnect_all():
    for port in list(st.session_state["conns"].keys()):
        _close_port(port)
    st.session_state["nodes"] = {}


def available_ports() -> list[str]:
    all_ports = [p.device for p in serial.tools.list_ports.comports()]
    return sorted([p for p in all_ports if "ACM" in p or "USB" in p])


# ─── Envio de comandos ───────────────────────────────────────────────────────────

def send_to_port(port: str, cmd: str):
    conn = st.session_state["conns"].get(port)
    if conn and conn["ser"]:
        try:
            conn["ser"].write(b"\n" + cmd.encode() + b"\n")
        except Exception:
            pass


def send_to_all(cmd: str):
    for port in st.session_state["conns"]:
        send_to_port(port, cmd)


def send_to_node(letter_or_id: str, cmd: str) -> bool:
    """Envia ao nó lógico SE ele estiver cabeado direto. Nós só-energia
    (relados) não podem receber comandos — retorna False."""
    target = digits(NODE_ID_BY_LETTER.get(letter_or_id.upper(), letter_or_id))
    for port, conn in st.session_state["conns"].items():
        if conn.get("own_id") == target:
            send_to_port(port, cmd); return True
    return False


def cabled_letters() -> list[str]:
    """Letras (A/B/C/D) dos nós atualmente cabeados direto."""
    rev = {v: k for k, v in NODE_ID_BY_LETTER.items()}
    out = []
    for conn in st.session_state["conns"].values():
        own = conn.get("own_id")
        if own in rev:
            out.append(rev[own])
    return sorted(out)


def send_rcmd(name: str, arg=None) -> bool:
    """Comando remoto via malha: manda 'rcmd <name> [arg]' a UM nó cabeado
    (prefere A, depois D), que faz broadcast e cada nó se autoconfigura.
    Funciona mesmo com B/C só na energia."""
    cmd = f"rcmd {name}" + (f" {arg}" if arg is not None else "")
    for letter in ("A", "D"):
        if send_to_node(letter, cmd):
            return True
    for port in st.session_state["conns"]:   # qualquer cabeado
        send_to_port(port, cmd)
        return True
    return False


def request_stats_soon(delay_s: float = 1.5):
    when = time.time() + delay_s
    for conn in st.session_state["conns"].values():
        conn["request_stats_at"] = when
