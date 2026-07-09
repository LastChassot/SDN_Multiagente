#!/bin/bash
set -e

PORTS=(ttyACM0 ttyACM1 ttyACM2 ttyUSB0)
NODES=(A B C D)

cd "$(dirname "$0")"
source ~/esp/esp-idf/export.sh > /dev/null 2>&1

for i in "${!PORTS[@]}"; do
    PORT="/dev/${PORTS[$i]}"
    NODE="${NODES[$i]}"

    echo ""
    echo "=== Node $NODE → $PORT ==="
    echo "Pressione BOOT no ESP e depois EN/RST. Quando estiver pronto, pressione Enter aqui."
    read -r

    idf.py -p "$PORT" flash
    echo "Node $NODE gravado com sucesso!"
done

echo ""
echo "Todos os nós gravados! Reconecte os terminais."
