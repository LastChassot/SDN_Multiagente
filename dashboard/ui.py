"""
ui.py — Renderização visual do dashboard SDN Mesh (multi-porta)

Conecta em todos os nós ao mesmo tempo. Cada cartão mostra os dados reais
do seu nó. O painel de estudos de caso (CE1–CE4) dirige os experimentos
em todos os nós de uma vez e mostra o resultado ao vivo.
"""

import streamlit as st
import streamlit.components.v1 as components
import time

from serial_comm import (
    NODE_LIST, NODE_ID_BY_LETTER,
    digits, node_name,
    connect_all, disconnect_all, available_ports,
    connected_states, state_for_node, is_any_connected, node_is_live,
    send_to_all, send_to_node, send_rcmd, request_stats_soon, cabled_letters,
)

# ─── Paleta de cores ──────────────────────────────────────────────────────────
ORANGE = "#FF6B00"
BLUE   = "#3b82f6"
RED    = "#ef4444"
GREEN  = "#16a34a"

LIGHT = dict(
    bg="#F9F8F4", bg_card="#FFFFFF", bg_sidebar="#F9F8F4",
    text="#1A1A1A", muted="#888888", border="#E5E7EB",
    node_offline="#BBBBBB", text_offline="#AAAAAA",
)
DARK = dict(
    bg="#0A0A0A", bg_card="#141414", bg_sidebar="#0A0A0A",
    text="#F1F5F9", muted="#6B7280", border="#374151",
    node_offline="#374151", text_offline="#6B7280",
)

SERIF = "Georgia, 'Times New Roman', 'Linux Libertine', serif"

KNOWN_IDS = {n["id"] for n in NODE_LIST}


def theme() -> dict:
    return DARK if st.session_state.get("dark_mode", False) else LIGHT


# ─── CSS global ───────────────────────────────────────────────────────────────

def inject_css():
    t = theme()
    st.markdown(f"""
<style>
html, body, [class*="css"] {{
    font-family: {SERIF} !important;
    background-color: {t["bg"]} !important;
    color: {t["text"]} !important;
}}
header[data-testid="stHeader"] {{ display: none !important; }}
[data-testid="stDecoration"], [data-testid="stToolbar"],
#MainMenu, footer {{ display: none !important; height: 0 !important; }}

[data-testid="block-container"], [data-testid="stMainBlockContainer"],
.main .block-container, section.main > div.block-container {{
    padding-top: 0.5rem !important;
    background-color: {t["bg"]} !important;
}}
.main, .stApp {{ background-color: {t["bg"]} !important; }}

section[data-testid="stSidebar"] {{
    transform: translateX(0) !important;
    min-width: 252px !important;
    display: flex !important;
    background-color: {t["bg_sidebar"]} !important;
    border-right: 1px solid {t["border"]} !important;
}}
section[data-testid="stSidebar"] > div:first-child {{
    background-color: {t["bg_sidebar"]} !important;
    padding-top: 0.2rem !important;
}}
[data-testid="stSidebarHeader"] {{ display: none !important; }}
[data-testid="stSidebarUserContent"] {{ padding-top: 0.9rem !important; }}
[data-testid="stSidebarCollapseButton"], [data-testid="collapsedControl"] {{
    display: none !important;
}}

[data-testid="stButton"] > button {{
    background: transparent !important;
    border: 1px solid {t["border"]} !important;
    color: {t["text"]} !important;
    font-family: {SERIF} !important;
    font-size: 0.875rem !important;
    border-radius: 4px !important;
    padding: 7px 12px !important;
    text-align: left !important;
    transition: all 0.25s ease !important;
    width: 100% !important;
}}
[data-testid="stButton"] > button:hover:not(:disabled) {{
    background-color: {ORANGE} !important;
    color: #FFFFFF !important;
    border-color: {ORANGE} !important;
}}
[data-testid="stButton"] > button:disabled {{
    border-color: {t["node_offline"]} !important;
    color: {t["muted"]} !important;
}}

[data-testid="stMetric"], [data-testid="metric-container"] {{
    background: {t["bg_card"]} !important;
    border: 1px solid {t["border"]} !important;
    padding: 0.75rem 1rem !important;
    box-shadow: 2px 2px 0 rgba(0,0,0,0.05) !important;
    border-radius: 6px !important;
}}
[data-testid="stMetricValue"] {{
    font-family: {SERIF} !important; color: {ORANGE} !important;
    font-size: 1.6rem !important; font-weight: 700 !important;
}}
[data-testid="stMetricLabel"] {{
    font-family: {SERIF} !important; font-style: italic !important;
    color: {t["muted"]} !important; font-size: 0.8rem !important;
    text-transform: none !important;
}}

h1, h2, h3, h4 {{ font-family: {SERIF} !important; color: {t["text"]} !important; }}
hr {{ border: none !important; border-top: 1px solid {t["border"]} !important;
    margin: 0.6rem 0 !important; }}

[data-baseweb="select"] > div {{
    border-radius: 4px !important; background-color: {t["bg_card"]} !important;
    border-color: {t["border"]} !important; color: {t["text"]} !important;
}}
[data-testid="stDataFrame"] {{ border-radius: 4px !important; }}
[data-testid="stAlert"] {{
    border-radius: 6px !important; border-left: 4px solid {ORANGE} !important;
    background: {t["bg_card"]} !important; color: {t["text"]} !important;
}}
[data-testid="stExpander"] {{ border: none !important; background: transparent !important; }}
[data-testid="stExpander"] details {{
    border: 1px solid {t["border"]} !important; border-radius: 6px !important;
    background: {t["bg_card"]} !important;
}}
[data-testid="stExpander"] summary p {{
    font-family: {SERIF} !important; color: {t["text"]} !important;
}}
[data-testid="stCode"], [data-testid="stCode"] pre, [data-testid="stCode"] code {{
    background: {t["bg_card"]} !important; color: {t["text"]} !important;
}}
.stCaption p, [data-testid="stCaptionContainer"] p {{
    font-style: italic !important; color: {t["muted"]} !important;
}}

.sb-label {{
    font-family: {SERIF}; font-style: italic; font-size: 0.95rem;
    border-bottom: 1px solid {t["border"]};
    padding-bottom: 4px; margin-bottom: 8px; margin-top: 0.4rem;
    color: {t["text"]};
}}
.stVerticalBlock {{ gap: 0.6rem !important; }}
section[data-testid="stSidebar"] .stVerticalBlock {{ gap: 0.4rem !important; }}
</style>
""", unsafe_allow_html=True)


# ─── Topologia SVG (global) ───────────────────────────────────────────────────

def render_topology():
    t = theme()
    s = st.session_state
    states = connected_states()
    by_id = {digits(st_.get("node_id", "")): st_ for st_ in states if st_.get("node_id")}
    online = {nid for nid, st_ in by_id.items() if node_is_live(st_)}

    # Enlaces reais: A vê B como vizinho → desenha A–B (não-direcionado)
    edges = set()
    for nid, st_ in by_id.items():
        if nid not in online:
            continue
        for nb in st_.get("neighbors", []):
            b = digits(nb["node_id"])
            if b in KNOWN_IDS and b != nid:
                edges.add(frozenset((nid, b)))

    now = time.time()
    anim_start = s.get("packet_anim_start", 0.0)
    anim_path  = s.get("packet_anim_path", [])

    pos = {n["id"]: (n["x"], n["y"]) for n in NODE_LIST}

    # Caminho ativo (A → via → D): nós e enlaces em azul enquanto há tráfego.
    path_active = bool(anim_path) and anim_start > 0 and (now - anim_start) < 6.0
    path_nodes = set(anim_path) if path_active else set()
    path_edges = set()
    if path_active:
        for i in range(len(anim_path) - 1):
            a, b = anim_path[i], anim_path[i + 1]
            if a in pos and b in pos:
                path_edges.add(frozenset((a, b)))

    # Linha azul idêntica à laranja (mesma grossura/dash/animação), só muda a cor.
    lines_html = ""
    for e in edges:
        a, b = tuple(e)
        x1, y1 = pos[a]; x2, y2 = pos[b]
        color = BLUE if e in path_edges else ORANGE
        lines_html += (
            f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}"'
            f' stroke="{color}" stroke-width="2.5" stroke-dasharray="10,5"'
            f' class="link" opacity="0.9"/>'
        )

    nodes_html = ""
    for node in NODE_LIST:
        nid, x, y, name = node["id"], node["x"], node["y"], node["name"]
        if nid in path_nodes:
            stroke = tc = BLUE
        elif nid in online:
            stroke = tc = ORANGE
        else:
            stroke, tc = t["node_offline"], t["text_offline"]
        nodes_html += f'''
        <g>
          <circle cx="{x}" cy="{y}" r="36" fill="{t["bg"]}" stroke="{stroke}" stroke-width="3"/>
          <text x="{x}" y="{y+5}" text-anchor="middle" fill="{tc}"
                font-family="{SERIF}" font-weight="700" font-size="15">{name}</text>
        </g>'''

    html = f"""<!DOCTYPE html>
<html><head><style>
* {{ margin:0; padding:0; }}
body {{ background:{t["bg"]}; border-top:1px solid {t["border"]};
       border-bottom:1px solid {t["border"]}; }}
svg {{ display:block; margin:0 auto; }}
.link {{ animation: dash 2s linear infinite; }}
@keyframes dash {{ to {{ stroke-dashoffset: -30; }} }}
</style></head>
<body>
<svg width="100%" height="230" viewBox="0 0 820 230" xmlns="http://www.w3.org/2000/svg">
  <rect width="820" height="230" fill="{t["bg"]}"/>
  {lines_html}
  {nodes_html}
</svg>
</body></html>"""
    components.html(html, height=238)


# ─── Cartões dos nós (dados reais por nó) ──────────────────────────────────────

def _flow_rows_html(flow_rows, muted, text):
    if not flow_rows:
        return '<div class="ft-empty">sem regras</div>'
    # Dedup por (dst, ação, próximo salto) — esconde entradas repetidas
    seen, uniq = set(), []
    for r in flow_rows:
        k = (digits(r.get("dst") or ""), r.get("action"), digits(r.get("next_hop") or ""))
        if k in seen:
            continue
        seen.add(k); uniq.append(r)
    flow_rows = uniq
    out = ""
    for r in flow_rows[:3]:
        if r["dst"]:
            d = digits(r["dst"])
            dst_lbl = "Todos" if d == "FFFFFFFF" else node_name(d)
        else:
            dst_lbl = f'ID …{r["flow_id"][-4:]}'
        act = (r["action"] or "REGRA").upper()
        cls = "bcast" if act == "BROADCAST" else ("fwd" if act == "FORWARD" else "oth")
        act_short = {"BROADCAST": "BCAST", "FORWARD": "FWD", "TO_CONTROL": "CTRL"}.get(act, act)
        via = ""
        if act == "FORWARD" and r.get("next_hop"):
            via = f' <span class="via">→{node_name(r["next_hop"]).split()[-1]}</span>'
        out += (
            f'<div class="frow"><span class="fdst">{dst_lbl}{via}</span>'
            f'<span class="badge {cls}">{act_short}</span>'
            f'<span class="fpkt">{r["pkts"]}</span></div>'
        )
    extra = len(flow_rows) - 3
    if extra > 0:
        out += f'<div class="ft-empty">+{extra} regra(s)</div>'
    return out


def render_book_cards():
    t = theme()
    s = st.session_state
    anim_start = s.get("packet_anim_start", 0.0)
    anim_path  = s.get("packet_anim_path", [])
    now = time.time()
    elapsed_ms = int((now - anim_start) * 1000) if anim_start > 0 else -1

    CARD_BG, CARD_BORDER = "#FFFFFF", "#1A1A1A"
    CARD_TEXT, CARD_MUTED, CARD_BODY = "#1A1A1A", "#555555", LIGHT["bg"]

    cards_html = ""
    for node in NODE_LIST:
        nid, name = node["id"], node["name"]
        letter = name.split()[-1]
        st_ = state_for_node(nid)
        online = node_is_live(st_)
        if online:
            band = ORANGE
            fv = st_.get("flow_version")
            rx = st_.get("rx_count")
            status = f'v{fv if fv is not None else "?"} · {rx if rx is not None else 0} rx'
            rows = _flow_rows_html(st_.get("flow_rows", []), CARD_MUTED, CARD_TEXT)
        else:
            band = t["node_offline"]
            status = "offline"
            rows = '<div class="ft-empty">—</div>'
        dim = "" if online else ' style="opacity:0.5;"'
        cards_html += f"""
        <div class="card" id="card-{nid}" data-orig="{band}"{dim}>
          <div class="band top" style="background:{band};">{name.upper()}</div>
          <div class="body">
            <div class="ft-title">Flow Table de {letter}</div>
            <div class="ft-rows">{rows}</div>
            <div class="status" id="st-{nid}">{status}</div>
          </div>
          <div class="band bot" style="background:{band};"></div>
        </div>"""

    html = f"""<!DOCTYPE html>
<html><head><style>
*{{box-sizing:border-box;margin:0;padding:0;}}
body{{background:{t["bg"]};font-family:{SERIF};padding:2px 0;}}
.row{{display:flex;gap:14px;}}
.card{{flex:1;border:1px solid {CARD_BORDER};display:flex;flex-direction:column;
  min-height:210px;background:{CARD_BG};box-shadow:3px 3px 0 rgba(0,0,0,0.05);
  border-radius:6px;overflow:hidden;transition:all .25s;}}
.band{{height:32px;display:flex;align-items:center;justify-content:center;
  color:#FFFFFF;font-weight:700;letter-spacing:1.5px;font-size:0.88rem;}}
.top{{border-bottom:1px solid {CARD_BORDER};}}
.bot{{height:12px;border-top:1px solid {CARD_BORDER};margin-top:auto;}}
.body{{padding:0.55rem 0.65rem;display:flex;flex-direction:column;flex:1;
  background:{CARD_BODY};text-align:center;}}
.ft-title{{font-style:italic;font-size:0.8rem;color:{CARD_MUTED};margin-bottom:0.35rem;}}
.ft-rows{{flex:1;}}
.frow{{display:flex;align-items:center;justify-content:space-between;gap:4px;
  padding:3px 2px;border-bottom:1px dashed #DDD;font-size:0.72rem;color:{CARD_TEXT};}}
.fdst{{flex:1;text-align:left;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;}}
.via{{color:{BLUE};}}
.badge{{border:1px solid;border-radius:9px;padding:0 6px;font-size:0.6rem;}}
.badge.bcast{{color:{GREEN};border-color:{GREEN};}}
.badge.fwd{{color:{BLUE};border-color:{BLUE};}}
.badge.oth{{color:{CARD_MUTED};border-color:{CARD_MUTED};}}
.fpkt{{color:{CARD_MUTED};font-size:0.66rem;min-width:22px;text-align:right;}}
.ft-empty{{font-style:italic;color:{CARD_MUTED};font-size:0.72rem;padding:4px 0;}}
.status{{font-size:0.78rem;font-style:italic;color:{CARD_MUTED};margin-top:0.35rem;}}
</style></head>
<body>
<div class="row">{cards_html}</div>
<script>
(function(){{
  const PATH={str(anim_path)}, ELAPSED_MS={elapsed_ms};
  const HOP_MS=700, TOTAL_MS=PATH.length*HOP_MS;
  function paint(nid,on){{
    const c=document.getElementById('card-'+nid); if(!c) return;
    const col=on?'{BLUE}':c.dataset.orig;
    c.querySelectorAll('.band').forEach(b=>b.style.background=col);
    c.style.boxShadow=on?'0 0 0 3px {BLUE},3px 3px 0 rgba(0,0,0,0.03)'
                        :'3px 3px 0 rgba(0,0,0,0.03)';
  }}
  function restore(){{PATH.forEach(n=>paint(n,false));}}
  function step(i){{
    if(i>=PATH.length){{restore();return;}}
    restore(); paint(PATH[i],true);
    setTimeout(()=>step(i+1),HOP_MS);
  }}
  if(ELAPSED_MS>=0&&ELAPSED_MS<TOTAL_MS){{
    const st=Math.floor(ELAPSED_MS/HOP_MS);
    setTimeout(()=>step(st),HOP_MS-(ELAPSED_MS%HOP_MS));
  }}
}})();
</script>
</body></html>"""
    components.html(html, height=232)


# ─── Sidebar ──────────────────────────────────────────────────────────────────

def render_sidebar() -> bool:
    t = theme()
    conns = st.session_state["conns"]
    connected = len(conns) > 0

    with st.sidebar:
        st.markdown('<div class="sb-label">Conexão</div>', unsafe_allow_html=True)
        if not connected:
            ports = available_ports()
            st.caption(f"{len(ports)} porta(s) detectada(s)")
            if st.button("🔌 Conectar todos os nós", use_container_width=True):
                n = connect_all()
                st.session_state["last_action"] = f"Conectado a {n} porta(s)."
                st.rerun()
        else:
            for port, conn in conns.items():
                own = conn.get("own_id")
                nm = node_name(own) if own else "…"
                st.success(f"{nm} — {port.split('/')[-1]}")
            if st.button("Desconectar todos", use_container_width=True):
                disconnect_all(); st.rerun()

        st.divider()

        st.markdown('<div class="sb-label">Ferramentas</div>', unsafe_allow_html=True)
        if st.button("Atualizar Flow Tables", use_container_width=True, disabled=not connected):
            send_to_all("stats")
        if st.button("Node Info (todos)", use_container_width=True, disabled=not connected):
            send_to_all("node_info")
        if st.button("Topologia (todos)", use_container_width=True, disabled=not connected):
            send_to_all("topology")
        if st.button("🧹 Limpar Flow Tables", use_container_width=True, disabled=not connected):
            send_rcmd("clear")
            request_stats_soon(2.5)
            st.session_state["last_action"] = "Flow tables zeradas em todos os nós (rcmd clear)."
            st.toast("Flow tables limpas", icon="🧹")

        st.divider()

        st.markdown('<div class="sb-label">Estudos de caso</div>', unsafe_allow_html=True)
        active = st.session_state.get("active_ce")
        labels = {
            "CE1": "CE1 — Failover por prioridade",
            "CE2": "CE2 — Partição e reunificação",
            "CE3": "CE3 — Decisão coletiva (MAS)",
            "CE4": "CE4 — Resiliência sob falha (MAS)",
        }
        for key, lbl in labels.items():
            mark = "▸ " if active == key else ""
            if st.button(mark + lbl, use_container_width=True, disabled=not connected, key=f"btn_{key}"):
                st.session_state["active_ce"] = key
                st.rerun()
        if active and st.button("✕ Fechar estudo de caso", use_container_width=True):
            st.session_state["active_ce"] = None
            st.rerun()

        st.markdown(
            f'<div style="font-family:{SERIF};font-style:italic;font-size:0.72rem;'
            f'color:{t["muted"]};margin-top:8px;">⟳ Auto-refresh 2s</div>',
            unsafe_allow_html=True,
        )
    return connected


# ─── Seletor de tema ──────────────────────────────────────────────────────────

def render_theme_switcher():
    dark = st.session_state.get("dark_mode", False)
    icon = "☼︎" if dark else "☾︎"
    st.markdown(
        f'<style>'
        f'.st-key-theme_btn{{position:fixed!important;top:0.7rem;right:1.4rem;'
        f'z-index:1000;width:auto!important;}}'
        f'.st-key-theme_btn button{{background:transparent!important;border:none!important;'
        f'box-shadow:none!important;font-size:1.9rem!important;padding:0 4px!important;'
        f'width:auto!important;min-height:0!important;color:{ORANGE}!important;line-height:1!important;}}'
        f'.st-key-theme_btn button p{{font-size:1.9rem!important;line-height:1!important;'
        f'color:{ORANGE}!important;}}'
        f'.st-key-theme_btn button:hover{{background:transparent!important;border:none!important;'
        f'opacity:0.7!important;color:{ORANGE}!important;}}'
        f'</style>',
        unsafe_allow_html=True,
    )
    if st.button(icon, key="theme_btn"):
        st.session_state["dark_mode"] = not dark
        st.rerun()


# ─── Estudos de caso ──────────────────────────────────────────────────────────

def _ce_header(num, titulo, objetivo):
    t = theme()
    st.markdown(
        f'<div style="font-family:{SERIF};font-size:1.25rem;font-weight:700;'
        f'color:{t["text"]};margin:0.2rem 0;">Estudo de Caso {num} — {titulo}</div>'
        f'<div style="font-family:{SERIF};font-style:italic;color:{t["muted"]};'
        f'font-size:0.86rem;margin-bottom:0.5rem;">{objetivo}</div>',
        unsafe_allow_html=True,
    )


def _path_from_forward(st_a):
    """Deriva 'A → X → D' a partir do último FORWARD observado em A."""
    if not st_a:
        return None
    lf = st_a.get("last_forward")
    if not lf:
        return None
    via = digits(lf["via"])
    return via


def _ce1_setup():
    # Via malha: cada nó monta o diamante e instala suas próprias rotas,
    # mesmo B/C estando só na energia.
    send_rcmd("diamond")
    send_rcmd("ce1")
    request_stats_soon(3.0)


def render_ce1():
    _ce_header("1", "Failover por prioridade [SDN]",
               "Diamante. A→D normalmente via B (prio 90); B cai, A recai via C (prio 70); D segue recebendo.")
    streaming = st.session_state.get("ce1_streaming", False)
    c1, c2 = st.columns(2)
    if c1.button("▶ Iniciar CE1 (monta tudo + tráfego)", use_container_width=True):
        _ce1_setup()
        st.session_state["ce1_streaming"] = True
        st.session_state["last_action"] = "CE1 iniciado: diamante montado, A enviando a D continuamente."
        st.toast("CE1 rodando — agora desconecte B", icon="▶")
        st.rerun()
    if c2.button("■ Parar / reiniciar CE1", use_container_width=True, disabled=not streaming):
        st.session_state["ce1_streaming"] = False
        st.toast("Tráfego parado", icon="■")
        st.rerun()

    # Tráfego contínuo: a cada refresh A manda um pacote a D e a animação
    # segue o caminho real reportado pelo log FORWARD do A.
    st_a = state_for_node(NODE_ID_BY_LETTER["A"])
    st_b = state_for_node(NODE_ID_BY_LETTER["B"])
    st_d = state_for_node(NODE_ID_BY_LETTER["D"])
    if streaming:
        # Pausa entre mensagens: envia no máx. 1 pacote a cada 4s (o
        # refresh é 2s, então sai em refreshes alternados).
        now = time.time()
        if now - st.session_state.get("ce1_last_send", 0.0) >= 4.0:
            send_to_node("A", "send_packet D081E4 CE1")
            st.session_state["ce1_last_send"] = now
            via0 = _path_from_forward(st_a)
            path = ["77A6AC", via0, "D081E4"] if via0 in KNOWN_IDS else ["77A6AC", "755EC0", "D081E4"]
            st.session_state["packet_anim_start"] = now
            st.session_state["packet_anim_path"]  = path
            request_stats_soon(1.0)
        st.success("Tráfego A→D ativo (1 pacote a cada ~4s). **Desconecte o nó B (USB)** "
                   "e observe o caminho mudar para via C em ~8s.")
    else:
        st.info("Clique em **Iniciar CE1**. Ele monta o diamante, instala as rotas (A: via B prio 90 / via C prio 70) "
                "e começa a enviar de A para D. Depois é só desconectar o B fisicamente.")

    via = _path_from_forward(st_a)
    if via == "755EC0":
        caminho, cor = "A → B → D (caminho primário)", BLUE
    elif via == "5A50FC":
        caminho, cor = "A → C → D (FAILOVER!)", GREEN
    else:
        caminho, cor = "— (aguardando tráfego)", theme()["muted"]

    m1, m2, m3, m4 = st.columns(4)
    m1.markdown(_metric_box("Caminho atual A→D", caminho, cor), unsafe_allow_html=True)
    m2.metric("Nó B", "ATIVO" if node_is_live(st_b) else "PERDIDO")
    m3.metric("Recebidos em D", (st_d.get("rx_count") if st_d else None) or 0)
    m4.metric("Descartes em A", (st_a.get("drops") if st_a else 0))


def render_ce2():
    _ce_header("2", "Partição e reunificação [SDN]",
               "Parte a rede em {A,B} e {C,D}. Cada metade mantém sua flow table; ao religar, a rede volta a concordar.")
    c1, c2 = st.columns(2)
    if c1.button("▶ 1. Particionar e divergir", use_container_width=True):
        send_rcmd("clear")            # zera tabelas (início limpo)
        send_rcmd("partition")        # particiona {A,B} | {C,D}
        # A partição só fica efetiva quando os vizinhos antigos expiram (~8s).
        # Instalar as regras ANTES disso faria a rede ainda cheia e uma regra
        # venceria a outra globalmente. Por isso adiamos a instalação.
        st.session_state["ce2_pending"] = "partition"
        st.session_state["ce2_at"] = time.time() + 11
        st.session_state["last_action"] = "CE2: limpando + particionando… regras distintas em ~11s."
        st.toast("Particionando (aguarde)", icon="✂️")
    if c2.button("▶ 2. Reunificar e reconciliar", use_container_width=True):
        send_rcmd("full")             # malha cheia: a regra alcança todos
        send_rcmd("clear")            # zera para a reconciliação ficar idêntica
        st.session_state["ce2_pending"] = "reunify"
        st.session_state["ce2_at"] = time.time() + 6
        st.session_state["last_action"] = "CE2: reunificando (malha cheia)… regra global em ~6s."
        st.toast("Reunificando (aguarde)", icon="🔗")

    # Instalação adiada: roda quando a topologia já estabilizou.
    pend = st.session_state.get("ce2_pending")
    if pend:
        rem = st.session_state.get("ce2_at", 0) - time.time()
        if rem > 0:
            alvo = "Partição" if pend == "partition" else "Malha cheia"
            st.info(f"⏳ {alvo} formando… instalando regra(s) em {int(rem) + 1}s.")
        else:
            if pend == "partition":
                send_to_node("A", "install_rule AAAA0001")   # só {A,B}
                send_to_node("D", "install_rule CCCC0001")   # só {C,D}
                st.session_state["last_action"] = "CE2: regras distintas instaladas (AAAA em {A,B}, CCCC em {C,D})."
            else:
                send_to_node("A", "install_rule FFFF0001")   # global
                st.session_state["last_action"] = "CE2: regra global FFFF instalada — deve replicar nos 4."
            request_stats_soon(4.0)
            st.session_state["ce2_pending"] = None

    # Veredito por PRESENÇA das regras-marcador (robusto a acúmulo entre
    # rodadas): AAAA só em {A,B}, CCCC só em {C,D}, FFFF (global) em todos.
    def _dsts(letter):
        s = state_for_node(NODE_ID_BY_LETTER[letter])
        if not node_is_live(s):
            return None
        return {digits(r.get("dst") or "") for r in s.get("flow_rows", [])}

    cols = st.columns(4)
    dsts = {}
    for col, letter in zip(cols, ["A", "B", "C", "D"]):
        s = state_for_node(NODE_ID_BY_LETTER[letter])
        d = _dsts(letter)
        dsts[letter] = d
        nrules = len(d) if d is not None else 0   # nº de regras distintas
        fv = s.get("flow_version") if s else None
        col.metric(f"Flow Table {letter}",
                   f"v{fv} · {nrules} regra(s)" if d is not None else "—")

    def has(letter, dst): return dsts[letter] is not None and dst in dsts[letter]
    online = [L for L in "ABCD" if dsts[L] is not None]

    ffff_all = bool(online) and all(has(L, "FFFF0001") for L in online)
    part_ok = (has("A", "AAAA0001") or has("B", "AAAA0001")) and \
              (has("C", "CCCC0001") or has("D", "CCCC0001")) and \
              not (has("C", "AAAA0001") or has("D", "AAAA0001")) and \
              not (has("A", "CCCC0001") or has("B", "CCCC0001"))

    if ffff_all:
        st.success("✅ Reunificada: a regra global (FFFF0001) foi replicada nos 4 nós — "
                   "o consenso voltou a abranger a rede inteira.")
    elif part_ok:
        st.warning("⚠️ Partição confirmada: a regra de {A,B} (AAAA0001) NÃO chegou a {C,D}, "
                   "e a de {C,D} (CCCC0001) NÃO chegou a {A,B} — consenso isolado por metade.")
    else:
        st.caption("Aguardando estabilizar (~5s após o clique; o consenso pode reescalonar). "
                   "Dica: para uma demonstração limpa, rode os passos 1 e 2 uma vez cada.")


def render_ce3():
    _ce_header("3", "Decisão coletiva por agregação [MAS]",
               "Cada agente publica uma leitura; ao cruzar o limiar, decidem coletivamente via Paxos. Todos convergem.")
    if st.button("▶ Iniciar CE3 (limiar + leituras)", use_container_width=True):
        send_rcmd("full")              # malha cheia: todos os agentes se falam (Paxos)
        send_rcmd("threshold", 50)     # via malha → todos definem o limiar
        send_rcmd("inject", 0)         # rearma (abaixo do limiar) → decisão limpa por borda
        # Injeta o valor alto só depois que a malha estabilizar, senão um nó
        # pode perder o COMMIT da decisão (mesmo problema de timing do CE2).
        st.session_state["ce_mas_pending"] = "ce3"
        st.session_state["ce_mas_at"] = time.time() + 6
        st.session_state["last_action"] = "CE3: formando malha + limiar… disparando decisão em ~6s."
        st.toast("CE3 iniciando (aguarde)", icon="🌡️")

    st.info("Limiar temp > 50 em todos; leituras 60 cruzam o limiar e disparam a decisão "
            "coletiva automática (ciclo cognitivo + Paxos). As decisões abaixo atualizam sozinhas.")
    _mas_deferred_trigger()
    send_to_all("mas_log")          # atualização contínua das decisões
    _render_mas_decisions()


def render_ce4():
    _ce_header("4", "Resiliência da decisão sob falha [MAS]",
               "Um agente cai no meio da deliberação; os demais decidem com quórum N−1. Ao voltar, fica claro o gap de sync.")
    st.info("**Antes de disparar, desconecte um nó** (ex.: C) fisicamente. Os demais ainda decidem com quórum N−1. "
            "Religue o nó e veja: ele terá MENOS decisões no log — a sincronização retroativa não existe (gap documentado).")
    if st.button("▶ Disparar decisão (quórum N−1)", use_container_width=True):
        send_rcmd("full")              # malha cheia entre os nós vivos
        send_rcmd("threshold", 50)     # via malha (o nó desconectado não recebe)
        send_rcmd("inject", 0)         # rearma (abaixo do limiar)
        st.session_state["ce_mas_pending"] = "ce4"
        st.session_state["ce_mas_at"] = time.time() + 6
        st.session_state["last_action"] = "CE4: formando malha entre os vivos… disparando em ~6s."
        st.toast("CE4 iniciando (aguarde)", icon="⚡")

    _mas_deferred_trigger()
    send_to_all("mas_log")          # atualização contínua das decisões
    _render_mas_decisions()


def _mas_deferred_trigger():
    """Injeta as leituras só quando a malha já estabilizou, para que a
    decisão coletiva alcance todos os nós vivos (evita nó perder o COMMIT)."""
    pend = st.session_state.get("ce_mas_pending")
    if not pend:
        return
    rem = st.session_state.get("ce_mas_at", 0) - time.time()
    if rem > 0:
        st.info(f"⏳ Malha estabilizando… disparando a decisão coletiva em {int(rem) + 1}s.")
    else:
        send_rcmd("inject", 60)
        st.session_state["ce_mas_pending"] = None
        st.session_state["last_action"] = "MAS: leituras injetadas (60) — decisão coletiva disparada."


def _render_mas_decisions():
    rows, counts = [], []
    online_sigs = []        # (cnt, (acao, param)) dos nós online com decisão
    online_total = 0
    detail, detail_src = [], None
    for letter in ["A", "B", "C", "D"]:
        st_ = state_for_node(NODE_ID_BY_LETTER[letter])
        if not node_is_live(st_):
            rows.append({"Nó": f"Nó {letter}", "Status": "🔴 offline",
                         "Decisões": "—", "Última decisão": "—",
                         "Valor agregado": "—", "Quórum": "—"})
            continue
        online_total += 1
        decs = st_.get("mas_decisions", [])
        n = st_.get("mas_log_count")
        cnt = n if n is not None else len(decs)
        counts.append(cnt)
        last = decs[-1] if (decs and cnt > 0) else None
        if cnt > 0 and last:
            online_sigs.append((cnt, (last["action"], last["param"])))
        rows.append({
            "Nó": f"Nó {letter}", "Status": "🟢 online", "Decisões": cnt,
            "Última decisão": (f'#{last["dec_id"]} {last["action"]}' if last else "—"),
            "Valor agregado": (last["param"] if last else "—"),
            "Quórum": (last["quorum"] if last else "—"),
        })
        if len(decs) > len(detail):   # nó com o log mais completo (cabeado)
            detail, detail_src = decs, letter

    # Veredito: convergência = todos os online concordam na MESMA decisão
    # (ação+valor). A contagem pode diferir por perdas de broadcast / nó que
    # retornou (gap do CE4) — isso é destacado à parte.
    decided = [s for s in online_sigs]
    sig_set = {s[1] for s in decided}
    if not decided:
        st.caption("Aguardando decisões… clique no botão acima; o resultado sai em alguns segundos.")
    elif len(decided) == online_total and len(sig_set) == 1:
        act, param = next(iter(sig_set))
        if len({s[0] for s in decided}) == 1:
            st.success(f"✅ Convergência total: todos os nós online decidiram **{act} = {param}** "
                       f"(mesmo nº de decisões).")
        else:
            st.success(f"✅ Convergência na decisão: todos decidiram **{act} = {param}**. "
                       f"O nº de decisões difere entre nós — perdas de broadcast ou nó que "
                       f"retornou sem sincronizar (gap do CE4).")
    elif len(decided) < online_total:
        st.warning("⚠️ Há nó(s) online SEM nenhuma decisão registrada — não convergiu "
                   "(perda de COMMIT ou malha ainda instável).")
    else:
        st.warning("⚠️ Nós com decisões diferentes entre si.")

    st.markdown("**Decisão coletiva por nó**")
    st.dataframe(rows, use_container_width=True, hide_index=True)

    if detail:
        st.markdown(f"**Log de decisões detalhado** (Nó {detail_src})")
        st.dataframe(
            [{"#": d["dec_id"], "Ação": d["action"],
              "Valor agregado": d["param"], "Quórum": d["quorum"]}
             for d in detail],
            use_container_width=True, hide_index=True,
        )


def _metric_box(label, value, color):
    t = theme()
    return (
        f'<div style="background:{t["bg_card"]};border:1px solid {t["border"]};'
        f'border-radius:6px;padding:0.75rem 1rem;box-shadow:2px 2px 0 rgba(0,0,0,0.05);">'
        f'<div style="font-family:{SERIF};font-style:italic;color:{t["muted"]};'
        f'font-size:0.8rem;">{label}</div>'
        f'<div style="font-family:{SERIF};font-weight:700;font-size:1.05rem;'
        f'color:{color};margin-top:2px;">{value}</div></div>'
    )


CE_RENDERERS = {"CE1": render_ce1, "CE2": render_ce2, "CE3": render_ce3, "CE4": render_ce4}


# ─── Conteúdo principal ───────────────────────────────────────────────────────

def _title(text, size="2rem", spacing="3px", mb="0"):
    t = theme()
    st.markdown(
        f'<div style="font-family:{SERIF};font-size:{size};font-weight:700;'
        f'text-align:center;text-transform:uppercase;letter-spacing:{spacing};'
        f'color:{t["text"]};margin:0 0 {mb};">{text}</div>',
        unsafe_allow_html=True,
    )


def render_main(connected: bool):
    t = theme()
    render_theme_switcher()
    _title("Dashboard Rede Mesh")
    st.markdown(
        f'<div style="font-family:{SERIF};font-style:italic;text-align:center;'
        f'color:{t["muted"]};font-size:0.85rem;margin-bottom:0.3rem;">'
        f'Protocolo SDN / ESP-NOW com Consenso Paxos · visão multi-nó</div>',
        unsafe_allow_html=True,
    )
    st.divider()

    if not connected:
        st.markdown(
            f'<div style="text-align:center;font-style:italic;color:{t["muted"]};padding:2rem;">'
            f'Ligue os ESP32 via USB e clique em <strong>Conectar todos os nós</strong> na barra lateral.</div>',
            unsafe_allow_html=True,
        )
        return

    # Métricas de rede
    states = connected_states()
    by_id = {digits(s.get("node_id", "")): s for s in states if s.get("node_id")}
    online = [nid for nid, s in by_id.items() if nid in KNOWN_IDS and node_is_live(s)]
    edges = set()
    for nid, s in by_id.items():
        if nid not in online:
            continue
        for nb in s.get("neighbors", []):
            b = digits(nb["node_id"])
            if b in KNOWN_IDS and b != nid:
                edges.add(frozenset((nid, b)))
    # Consistência por CONTEÚDO (mesmas regras), não só nº de versão — duas
    # partições podem ter o mesmo número de versão com regras diferentes.
    def _sig(s):
        return tuple(sorted((digits(r.get("dst") or ""), (r.get("action") or ""))
                            for r in s.get("flow_rows", [])))
    sigs = [_sig(by_id[nid]) for nid in online]
    consistent = len(online) > 0 and len(set(sigs)) == 1
    vers = [by_id[nid].get("flow_version") for nid in online
            if by_id[nid].get("flow_version") is not None]
    st_d = state_for_node("D081E4")

    c1, c2, c3, c4 = st.columns(4)
    c1.metric("Nós online", f"{len(online)}/4")
    c2.metric("Enlaces ativos", len(edges))
    c3.metric("Flow Table", "consistente ✓" if consistent else ("⚠ divergente" if online else "—"))
    c4.metric("Recebidos em D", (st_d.get("rx_count") if st_d else None) or 0)

    st.divider()
    _title("Topologia", size="1.3rem", spacing="2px", mb="0.4rem")
    render_topology()

    la = st.session_state.get("last_action")
    if la:
        # Mensagem nova → reinicia o relógio; some após 60s.
        if st.session_state.get("_last_action_shown") != la:
            st.session_state["_last_action_shown"] = la
            st.session_state["_last_action_ts"] = time.time()
        if time.time() - st.session_state.get("_last_action_ts", 0) < 60:
            st.info(f"↳ {la}")
        else:
            st.session_state["last_action"] = ""

    st.divider()
    _title("Estado dos Nós", size="1.3rem", spacing="2px", mb="0.4rem")
    render_book_cards()

    # Painel do estudo de caso ativo
    active = st.session_state.get("active_ce")
    if active in CE_RENDERERS:
        st.divider()
        CE_RENDERERS[active]()

    st.divider()
    with st.expander("Logs seriais por nó"):
        tabs = st.tabs([node_name(s.get("node_id", "")) if s.get("node_id") else "…"
                        for s in states] or ["—"])
        for tab, s in zip(tabs, states):
            with tab:
                st.code("\n".join(list(s["raw_log"])[-40:]), language=None)
