#!/bin/sh

set -eu

if [ "$#" -ne 1 ]; then
    echo "usage: sh proofs/check-v1i.sh PATH_TO_MOHEX" >&2
    exit 2
fi

engine=$1
checker=tools/check_edge_template.py
timeout=${MOHEX_TIMEOUT:-43200}
seed_timeout=${MOHEX_SEED_TIMEOUT:-43200}
jobs=${MOHEX_JOBS:-8}

python3 "$checker" V1i --mode validity --engine "$engine" --timeout "$timeout" \
    --jobs "$jobs" --exclude V1i:g15 --exclude V1i:g17
python3 "$checker" V1i --mode validity --engine "$engine" --timeout "$timeout" \
    --jobs 1 --only V1i:g15
python3 "$checker" --engine "$engine" --timeout "$timeout" \
    --seed-timeout "$seed_timeout" \
    --jobs 1 --recipe proofs/v1i-g17-validity.json

python3 "$checker" V1i --mode minimality --engine "$engine" \
    --timeout "$timeout" \
    --jobs "$jobs" --exclude V1i:i13
python3 "$checker" --engine "$engine" --timeout "$timeout" \
    --seed-timeout "$seed_timeout" \
    --jobs 1 --recipe proofs/v1i-i13-minimality.json
