# SDN Multiagente em Rede Mesh sobre ESP32

Firmware de uma rede **SDN (Software-Defined Networking) distribuída** para microcontroladores **ESP32**, usando **ESP-NOW** como malha sem fio, **Paxos** para consistência forte da tabela de fluxos e uma camada **MAS (sistema multiagente)** para decisão coletiva. Acompanha um **dashboard em Streamlit** para operação e visualização de múltiplos nós em tempo real.

> Trabalho de Conclusão de Curso (TCC I) — Engenharia, UFSC.

---

## Visão geral

Cada ESP32 executa um firmware idêntico e assume simultaneamente os papéis de **plano de dados**, **plano de controle** e **agente**. Não há controlador central: a topologia é autodescoberta por *beacons*, as regras de encaminhamento são acordadas por consenso Paxos entre os nós, e decisões de alto nível (ex.: alerta por limiar) emergem de um ciclo cognitivo multiagente coordenado pela mesma malha.

```
        ┌──────────┐   ESP-NOW    ┌──────────┐
        │  Nó A    │◄────────────►│  Nó B    │
        │ (coletor)│              │          │
        └────┬─────┘              └────┬─────┘
             │                         │
        ┌────┴─────┐              ┌────┴─────┐
        │  Nó C    │◄────────────►│  Nó D    │
        │          │              │ (coletor)│
        └──────────┘              └──────────┘
   Nós "coletores" têm cabo de dados e reportam a malha inteira ao dashboard.
```

## Arquitetura do firmware

O firmware roda sobre **FreeRTOS**, organizado em tasks com prioridades distintas:

| Task | Prioridade | Cadência | Função |
|------|-----------|----------|--------|
| Consensus | 5 | 20 ms | Paxos da flow table (maior prioridade: fecha rodadas antes dos planos agirem) |
| ControlPlane | 4 | 50 ms | Instalação/gerência de regras |
| DataPlane | 3 | 10 ms | Encaminhamento por *match/action* |
| MASAgent | 3 | 100 ms | Ciclo cognitivo multiagente |
| TopologyDiscovery | 2 | 2 s | Beacons, vizinhança, comandos remotos, recuperação |
| Telemetry | 1 | 2 s | Telemetria para o dashboard |
| Console | 1 | — | CLI serial de testes |

**Módulos** (`main/src/`, `main/include/`): `mesh_network`, `sdn_consensus`, `sdn_control_plane`, `sdn_data_plane`, `sdn_flow_table`, `mas_agent`, `mas_cli`, `demo_functions` (CLI + comando remoto + telemetria de coletor).

**Tipos de pacote ESP-NOW:** `0x01` DATA · `0x02` CONTROL · `0x03` CONSENSUS · `0x04` TOPOLOGY · `0x05–0x0A` MAS · `0x0B` TELEMETRY (coletor) · `0x0C` REMOTE_CMD.

## Funcionalidades

- **SDN** — autodescoberta por beacons (2 s, timeout de 8 s); consenso Paxos (`PREPARE→PROMISE→ACCEPT→ACCEPTED→COMMIT`) com escalonamento de NACK para *liveness*; flow table com ações `FORWARD`/`DROP`/`BROADCAST`/`TO_CONTROL`; **failover por prioridade** que pula o próximo salto morto e reverte quando o vizinho volta; *gate* de allowlist na recepção, transformando a lista de vizinhos em enlace lógico real.
- **Recuperação** — detecção de isolamento, desativação temporária de filtro e reingresso de vizinho ao reaparecer; modo degradado após isolamento prolongado.
- **Telemetria + nó coletor** — cada nó difunde sua telemetria pela malha; os nós cabeados a reimprimem na serial, permitindo observar a rede inteira (incluindo partições) a partir de poucos cabos.
- **Comando remoto pela malha (`rcmd`)** — um nó cabeado reconfigura todos os demais pela malha (`diamond`, `partition`, `chain`, `full`, `ce1`, `threshold`, `inject`, `clear`), cada um se autoconfigurando pelo próprio `node_id`.
- **MAS** — estados ambientais publicados a cada ~1,5 s; ciclo cognitivo disparado por **borda** de limiar (uma decisão por travessia); consenso Paxos entre agentes; líder = nó vivo de menor `node_id`; log de decisões.

## Estudos de caso

| # | Nome | Domínio | O que demonstra |
|---|------|---------|-----------------|
| **CE1** | Failover por prioridade | SDN | Rota A→D via B; ao cair B, recai via C e reverte ao religar B |
| **CE2** | Partição / reunificação | SDN | Divergência de regras entre metades isoladas e reconvergência ao reunir |
| **CE3** | Decisão coletiva por agregação | MAS | Média de leituras cruza o limiar → decisão coletiva via Paxos |
| **CE4** | Resiliência da decisão sob falha | MAS | Decisão com quórum N−1 quando um nó cai |

### Resultados medidos no hardware

- Latência de consenso (commit Paxos SDN): **~98 ms** em média.
- Janela de detecção de perda de vizinho: **~8 s**, consistente.
- Latência da decisão coletiva (CE3): **~1,0 s** da injeção à proposta do líder.
- CE2: metades divergem durante a partição e os quatro nós reconvergem após a reunião.

## Estrutura do repositório

```
.
├── main/                  # Firmware ESP-IDF
│   ├── main.c             # app_main: init, tasks e dispatch de pacotes
│   ├── include/           # Headers públicos dos módulos
│   └── src/               # Implementação dos módulos (.c / .cpp)
├── dashboard/             # Dashboard Streamlit (Python)
│   ├── dashboard.py       # App principal
│   ├── serial_comm.py     # Leitura serial e estado por node_id
│   ├── ui.py              # Visualização (topologia SVG, cartões, painéis CE)
│   └── requirements.txt
├── CMakeLists.txt         # Projeto ESP-IDF (nível superior)
├── sdkconfig              # Configuração do ESP-IDF
└── flash_all.sh           # Script interativo de gravação
```

## Como compilar e gravar (firmware)

Requer **ESP-IDF v5.3+** instalado.

```bash
# Ativa o ambiente do ESP-IDF (ajuste o caminho conforme sua instalação)
source ~/esp/esp-idf/export.sh

# Compila
idf.py build

# Grava em um nó (auto-reset; não é preciso segurar BOOT)
idf.py -p /dev/ttyUSB0 flash
```

> Não há OTA: cada nó precisa ser gravado uma vez via cabo de dados. O mesmo binário roda em todos os nós — a identidade vem do MAC/`node_id` lido em tempo de execução.

## Como rodar o dashboard

```bash
cd dashboard
pip install -r requirements.txt
streamlit run dashboard.py --server.headless true --server.port 8501
# abre em http://localhost:8501
```

> O usuário precisa estar no grupo `dialout` para acessar as portas seriais (`sudo usermod -aG dialout $USER`, depois reabrir a sessão). O dashboard detecta portas `ttyACM*`/`ttyUSB*` (Linux). Recomendado: dois nós com cabo de dados (coletores) e os demais só na energia.

## Tecnologias

- **Firmware:** C / C++, ESP-IDF (FreeRTOS), ESP-NOW
- **Consenso:** Paxos (implementação própria, alocação estática)
- **Dashboard:** Python, Streamlit
