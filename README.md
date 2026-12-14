# Sistemas Operativos 2026/27 - Trabalho Prático 3 (Simulador concorrente)

Autor: Diogo Pardal - a22407327

Repositório: https://github.com/DiogoPardal/Trabalho-de-Sistemas-Operativos-3

Base: simulador do Trabalho 2 (VM FIFO, RANDOM, LRU, NRU, CLOCK), estendido com:

- escalonadores **FIFO**, **RR** e **MLFQ** (`--sched`);
- vários **cores** (`--cores N`), cada um simulado por uma thread `core_worker`;
- thread `command_worker` (pedidos das aplicações) e thread `block_worker` (fim das E/S);
- sincronização com **mutexes** (exclusão mútua) e **variáveis de condição** (espera por trabalho);
- `demo.sh`: demonstração caixa-preta (esperado vs. obtido, PASS/FAIL) com 2-3 cenários por algoritmo.

## Compilar (Dolos)

```sh
cmake -S . -B build
cmake --build build
```

## Executar

```sh
# simulador + aplicações (logs em NOME-ossim.log e NOME-apps.log)
./run.sh --cores 2 --sched RR --slice 100 --vm LRU --vpages 10 --pframes 6 --threshold 2 \
         --out exemplo --scen testes/conc/app1.csv --scen testes/conc/app2.csv --scen testes/conc/app3.csv

# demonstração completa (cerca de 2 min): 44 verificações PASS/FAIL
./demo.sh            # tudo
./demo.sh vm         # só substituição de páginas
./demo.sh sched      # só escalonamento
./demo.sh conc       # só concorrência (inclui 6 e 8 apps em 4 cores)
./demo.sh multi      # só 6 e 8 aplicações em 4 cores
```

Parâmetros do `ossim`:

| Parâmetro | Valores | Omissão |
|---|---|---|
| `--cores N` | 1..16 | 1 |
| `--sched` | FIFO, RR, MLFQ | FIFO |
| `--slice MS` | time-slice do RR | 500 |
| `--boost MS` | período do boost do MLFQ (0 = sem boost) | 2000 |
| `--vm` | FIFO, RANDOM, LRU, NRU, CLOCK | FIFO |
| `--vpages`, `--pframes`, `--threshold`, `--seed` | como no Trabalho 2 | 16, 10, 3, 1 |

`run.sh` aceita ainda `--stagger MS` (arranca as aplicações desfasadas, para fixar a ordem de
chegada) e `--out NOME` (nome dos logs).

## Ler o log

Cada linha tem o tempo de simulação e a thread que a escreveu:

```
[   143 ms][CORE1] [SCHED] CORE1 escolhe pid=905 (RR) | prontos: []
[   143 ms][CORE1] [VM] LRU VITIMA: pid=902 pagina=1 frame=0 dirty=1 -> swap-out
[   559 ms][BLOCK] pid=905 fim do bloqueio -> command queue
```

## Estrutura

- `ossim.c` - `main`, lançamento das threads, `core_worker`, `command_worker`, `block_worker`.
- `scheduler.c` - FIFO, RR, MLFQ, ready queue partilhada (mutex + variável de condição).
- `queue.c` - command queue e blocked queue (um mutex por fila), `check_new_commands`, `check_blocked_queue`.
- `virtmem.c` - memória virtual (protegida por `vm_lock`).
- `log.c` / `log.h` - logging com tempo e nome da thread.
- `testes/vm`, `testes/sched`, `testes/conc` - inputs dos cenários; `demo.sh` - verificações.
- `tools/vmref.py` - oráculo independente usado para calcular os valores esperados de VM.
- `relatorio/` - relatório.

## Criar o ZIP

```sh
cmake --build build --target archive     # -> build/entrega.zip
```
