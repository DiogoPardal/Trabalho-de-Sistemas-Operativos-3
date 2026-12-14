#!/bin/sh
# Corre o ossim e a(s) application, cada um com o output para um .log.
#
#   ./run.sh [argumentos do ossim] --scen ficheiro.csv [--scen ficheiro2.csv ...]
#
# Todos os argumentos que nao sao --scen sao passados ao ossim (ver ./build/ossim --help).
# Cria ossim-<datetime>.log e basic-<datetime>.log na pasta atual.
# BUILD_DIR (por omissao: build ou cmake-build-debug) indica onde estao os binarios.

usage() {
    cat <<USAGE
Uso: $0 [argumentos do ossim] --scen ficheiro.csv [--scen ficheiro2.csv ...]

Arranca o ossim, corre uma application por cada --scen (em simultaneo), termina o
ossim no fim e guarda o output em:
  ossim-<data-hora>.log   output do simulador (inclui a linha "stats")
  basic-<data-hora>.log   output da(s) aplicacao(oes)

Opcoes:
  --scen FICHEIRO     perfil .csv de uma aplicacao (obrigatorio e pode repetir)
  --stagger MS        intervalo entre o arranque de cada aplicacao (omissao: 0 = todas juntas)
  --out NOME          nome base dos logs: NOME-ossim.log e NOME-apps.log
  --vpages N           paginas virtuais por processo       (omissao: 16)
  --pframes N          frames fisicas                      (omissao: 10)
  --threshold N       frames livres minimas               (omissao: 3)
  --vm ALGO           FIFO | RANDOM | LRU | NRU | CLOCK   (omissao: FIFO)
  --seed N             semente do RANDOM (omissao: 1)
  --sched ALGO        FIFO | RR | MLFQ                    (omissao: FIFO)
  --cores N           numero de cores (threads core_worker) (omissao: 1)
  --slice MS          time-slice do RR                    (omissao: 500)
  --boost MS          periodo do boost do MLFQ            (omissao: 2000)
  -h, --help          mostra esta ajuda

Qualquer outro argumento e passado tal e qual ao ossim.
Variavel BUILD_DIR: pasta dos binarios (omissao: build ou cmake-build-debug).

Exemplos:
  $0 --vpages 10 --pframes 3 --threshold 1 --vm FIFO --scen cenarios/comparar_fifo_lru.csv
  $0 --vpages 10 --pframes 3 --threshold 1 --vm LRU --scen cenarios/comparar_fifo_lru.csv
USAGE
}

[ $# -eq 0 ] && { usage; exit 0; }

# Separa --scen FICHEIRO (guardados em SCENS) dos restantes argumentos (para o ossim).
SCENS=""
STAGGER=0
OUT=""
n=$#
while [ $n -gt 0 ]; do
    a="$1"; shift; n=$((n - 1))
    case "$a" in
        -h|--help) usage; exit 0 ;;
        --scen)
            [ $n -gt 0 ] || { echo "Erro: --scen precisa de um ficheiro." >&2; usage >&2; exit 1; }
            SCENS="$SCENS $1"; shift; n=$((n - 1)) ;;
        --stagger) STAGGER="$1"; shift; n=$((n - 1)) ;;
        --out) OUT="$1"; shift; n=$((n - 1)) ;;
        *) set -- "$@" "$a" ;;   # fica para o ossim (rodado para o fim da lista)
    esac
done
# Os argumentos do ossim ficaram em "$@".
[ -n "$SCENS" ] || { echo "Erro: indique pelo menos um --scen ficheiro.csv." >&2; usage >&2; exit 1; }
for f in $SCENS; do
    [ -f "$f" ] || { echo "Erro: ficheiro nao encontrado: $f" >&2; exit 1; }
done

if [ -z "$BUILD_DIR" ]; then
    for d in build cmake-build-debug; do
        [ -x "$d/ossim" ] && [ -x "$d/application" ] && BUILD_DIR="$d" && break
    done
fi
if [ -z "$BUILD_DIR" ] || [ ! -x "$BUILD_DIR/ossim" ] || [ ! -x "$BUILD_DIR/application" ]; then
    echo "Nao encontrei ossim e application compilados (build/ ou cmake-build-debug/)." >&2
    echo "Compile os dois alvos primeiro (ver README.md)." >&2
    exit 1
fi

STAMP=$(date +%Y%m%d-%H%M%S)
if [ -n "$OUT" ]; then
    OSSIM_LOG="$OUT-ossim.log"
    APP_LOG="$OUT-apps.log"
    : > "$APP_LOG"
else
    OSSIM_LOG="ossim-$STAMP.log"
    APP_LOG="basic-$STAMP.log"
fi

if [ -S /tmp/scheduler.sock ]; then
    echo "Ja existe um socket /tmp/scheduler.sock. Termine o outro simulador antes de continuar." >&2
    exit 1
fi

"$BUILD_DIR/ossim" "$@" > "$OSSIM_LOG" 2>&1 &
OSSIM_PID=$!

# Espera que o ossim crie o socket (ou falhe a arrancar).
i=0
while [ ! -S /tmp/scheduler.sock ]; do
    if ! kill -0 "$OSSIM_PID" 2>/dev/null; then
        echo "O ossim terminou ao arrancar. Ver $OSSIM_LOG" >&2
        cat "$OSSIM_LOG" >&2
        exit 1
    fi
    i=$((i + 1))
    [ $i -gt 50 ] && { echo "Timeout a esperar pelo ossim" >&2; kill "$OSSIM_PID"; exit 1; }
    sleep 0.1
done

echo "ossim:       $BUILD_DIR/ossim $*  ->  $OSSIM_LOG"
echo "application:$SCENS  ->  $APP_LOG"

# Uma application por ficheiro, em simultaneo (ou desfasadas --stagger ms).
APP_PIDS=""
FIRST=1
for f in $SCENS; do
    if [ "$FIRST" -eq 0 ] && [ "$STAGGER" -gt 0 ]; then
        sleep "$(awk "BEGIN{print $STAGGER/1000}")"
    fi
    FIRST=0
    "$BUILD_DIR/application" "$f" >> "$APP_LOG" 2>&1 &
    APP_PIDS="$APP_PIDS $!"
done
APP_FAILED=0
for app_pid in $APP_PIDS; do
    wait "$app_pid" || APP_FAILED=1
done

# Pequena pausa para o ossim imprimir os totais e termina-o (Ctrl-C).
sleep 1
kill -INT "$OSSIM_PID" 2>/dev/null
wait "$OSSIM_PID" 2>/dev/null

echo "Concluido."
grep -a "stats" "$OSSIM_LOG"
grep -a "finished at" "$APP_LOG"
[ "$APP_FAILED" -eq 0 ] || { echo "Uma aplicacao falhou. Ver $APP_LOG" >&2; exit 1; }
