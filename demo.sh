#!/bin/sh
# =============================================================================
# demo.sh - demonstracao "caixa preta" do simulador (Trabalho Pratico 3)
#
# Cada cenario corre o ossim + aplicacao(oes) reais (via run.sh), le apenas o
# output (logs) e compara o RESULTADO OBSERVADO com o RESULTADO ESPERADO.
# No fim de cada linha aparece PASS ou FAIL.
#
#   ./demo.sh            corre tudo
#   ./demo.sh vm         so substituicao de paginas
#   ./demo.sh sched      so escalonamento
#   ./demo.sh conc       so concorrencia (threads, cores, combinacoes, muitas apps)
#   ./demo.sh multi      so 6 e 8 aplicacoes em 4 cores
#
# Os logs de cada cenario ficam em registos/<cenario>-ossim.log e -apps.log.
# Os valores esperados de VM foram calculados a mao e confirmados pelo oraculo
# independente tools/vmref.py (python3 tools/vmref.py FRAMES THRESHOLD ALG SEQ).
# =============================================================================

cd "$(dirname "$0")" || exit 1
LOGDIR=registos
mkdir -p "$LOGDIR"
WHAT="${1:-all}"
NPASS=0
NFAIL=0

# ---------------------------------------------------------------- utilitarios
run() {   # run NOME [args do run.sh...]
    name="$1"; shift
    ./run.sh --out "$LOGDIR/$name" "$@" > "$LOGDIR/$name-run.txt" 2>&1
}
olog() { echo "$LOGDIR/$1-ossim.log"; }
alog() { echo "$LOGDIR/$1-apps.log"; }

victims() {   # paginas expulsas, por ordem
    grep -a "VITIMA" "$(olog "$1")" | sed 's/.*pagina=\([0-9]*\).*/\1/' | paste -sd, -
}
stat_of() {   # stat_of NOME faults|swap-in|swap-out|accesses
    grep -a "stats: accesses" "$(olog "$1")" | sed "s/.* $2=\([0-9]*\).*/\1/"
}
finish_order() {   # nomes das aplicacoes por ordem de fim
    grep -a "finished at time" "$(alog "$1")" \
        | sed 's/Application \([^ ]*\) .*time \([0-9]*\) ms.*/\2 \1/' | sort -n | awk '{print $2}' | paste -sd, -
}
finish_time() {   # finish_time NOME APP
    grep -a "Application $2 (PID [0-9]*) finished" "$(alog "$1")" | sed 's/.*time \([0-9]*\) ms.*/\1/'
}
pid_of() {   # pid_of NOME APP
    grep -a "Application $2 (PID [0-9]*) finished" "$(alog "$1")" | sed 's/.*(PID \([0-9]*\)).*/\1/'
}
dispatch_seq() {   # sequencia de nomes escolhidos pelos cores
    n="$1"; seq=$(grep -a "escolhe pid=" "$(olog "$n")" | sed 's/.*pid=\([0-9]*\).*/\1/' | paste -sd' ' -)
    for app in $(grep -a "finished at time" "$(alog "$n")" | sed 's/Application \([^ ]*\) (PID \([0-9]*\)).*/\1=\2/'); do
        a=${app%%=*}; p=${app#*=}
        seq=$(echo " $seq " | sed "s/ $p / $a /g; s/ $p / $a /g")
    done
    echo $seq | tr ' ' ','
}
victims_resident() {   # invariante: cada vitima estava residente no ultimo "frames"
    awk '/frames \(pid:pagina\)/ {last=$0}
         /VITIMA/ { match($0,/pid=[0-9]+/); pid=substr($0,RSTART+4,RLENGTH-4);
                    match($0,/pagina=[0-9]+/); pg=substr($0,RSTART+7,RLENGTH-7);
                    if (index(last, pid ":p" pg " ")==0 && index(last, pid ":p" pg)==0) bad++ }
         END { print (bad ? "NAO" : "SIM") }' "$(olog "$1")"
}

check() {   # check ID "descricao" ESPERADO OBSERVADO
    if [ "$3" = "$4" ]; then r="PASS"; NPASS=$((NPASS + 1)); else r="FAIL"; NFAIL=$((NFAIL + 1)); fi
    printf "%-10s %-58s\n           esperado: %-40s obtido: %-40s %s\n" "$1" "$2" "$3" "$4" "$r"
}
section() { printf "\n=== %s ===\n" "$1"; }

VMARGS="--sched FIFO --cores 1 --vpages 10"

# ======================================================================= VM
if [ "$WHAT" = all ] || [ "$WHAT" = vm ]; then
section "SUBSTITUICAO DE PAGINAS (1 aplicacao, 1 core, escalonador FIFO)"

# ---- FIFO
run vm-fifo-belady4 $VMARGS --pframes 4 --threshold 1 --vm FIFO --scen testes/vm/belady.csv
run vm-fifo-belady5 $VMARGS --pframes 5 --threshold 1 --vm FIFO --scen testes/vm/belady.csv
f4=$(stat_of vm-fifo-belady4 faults); f5=$(stat_of vm-fifo-belady5 faults)
check VM-FIFO-1 "Anomalia de Belady: faltas com 4 e com 5 frames" "4f=9,5f=10" "4f=$f4,5f=$f5"
check VM-FIFO-1b "vitimas com 4 frames (ordem de chegada)" "1,2,3,4,1,2" "$(victims vm-fifo-belady4)"
run vm-fifo-hot $VMARGS --pframes 4 --threshold 1 --vm FIFO --scen testes/vm/hot_scan.csv
check VM-FIFO-2 "Paginas quentes: FIFO expulsa 1 e 2 apesar do uso" "1,2,3,4,1,2,5,6 f=12" "$(victims vm-fifo-hot) f=$(stat_of vm-fifo-hot faults)"
run vm-fifo-grande $VMARGS --pframes 5 --threshold 2 --vm FIFO --scen testes/vm/grande.csv
check VM-FIFO-3 "Sequencia grande (40 acessos) = oraculo" "21/13/13" "$(stat_of vm-fifo-grande faults)/$(stat_of vm-fifo-grande swap-in)/$(stat_of vm-fifo-grande swap-out)"
check VM-FIFO-3b "vitimas = oraculo" "1,4,7,2,8,5,7,6,8,2,1,3,6,4,2,5,3,4" "$(victims vm-fifo-grande)"

# ---- LRU
run vm-lru-hot $VMARGS --pframes 4 --threshold 1 --vm LRU --scen testes/vm/hot_scan.csv
check VM-LRU-1 "Paginas quentes: LRU nunca expulsa 1 nem 2" "3,4,5,6 f=8" "$(victims vm-lru-hot) f=$(stat_of vm-lru-hot faults)"
run vm-lru-loop $VMARGS --pframes 4 --threshold 1 --vm LRU --scen testes/vm/loop.csv
check VM-LRU-2 "Ciclo maior que a memoria: 100% de faltas" "20/20" "$(stat_of vm-lru-loop faults)/$(stat_of vm-lru-loop accesses)"
run vm-lru-belady5 $VMARGS --pframes 5 --threshold 1 --vm LRU --scen testes/vm/belady.csv
run vm-lru-belady4 $VMARGS --pframes 4 --threshold 1 --vm LRU --scen testes/vm/belady.csv
check VM-LRU-2b "Sem anomalia de Belady: mais frames, menos faltas" "4f=10,5f=8" "4f=$(stat_of vm-lru-belady4 faults),5f=$(stat_of vm-lru-belady5 faults)"
run vm-lru-grande $VMARGS --pframes 5 --threshold 2 --vm LRU --scen testes/vm/grande.csv
check VM-LRU-3 "Sequencia grande = oraculo (faltas/in/out)" "22/14/13" "$(stat_of vm-lru-grande faults)/$(stat_of vm-lru-grande swap-in)/$(stat_of vm-lru-grande swap-out)"
check VM-LRU-3b "vitimas = oraculo" "4,7,1,2,5,7,8,6,2,8,3,1,6,4,2,3,4,5,4" "$(victims vm-lru-grande)"

# ---- NRU
run vm-nru-clean $VMARGS --pframes 4 --threshold 1 --vm NRU --scen testes/vm/nru_clean.csv
run vm-fifo-clean $VMARGS --pframes 4 --threshold 1 --vm FIFO --scen testes/vm/nru_clean.csv
check VM-NRU-1 "Prefere paginas limpas: menos swap-out que FIFO" "NRU=1,FIFO=3" "NRU=$(stat_of vm-nru-clean swap-out),FIFO=$(stat_of vm-fifo-clean swap-out)"
check VM-NRU-1b "vitimas (classe mais baixa)" "5,5" "$(victims vm-nru-clean)"
run vm-nru-loop $VMARGS --pframes 4 --threshold 1 --vm NRU --scen testes/vm/loop.csv
check VM-NRU-2 "Periodos de R: no ciclo faz menos faltas que LRU" "18 1,2,3,4,1,2,3,4,1,2,3,4,1,5" "$(stat_of vm-nru-loop faults) $(victims vm-nru-loop)"
run vm-nru-grande $VMARGS --pframes 5 --threshold 2 --vm NRU --scen testes/vm/grande.csv
check VM-NRU-3 "Sequencia grande = oraculo (faltas/in/out)" "23/15/12" "$(stat_of vm-nru-grande faults)/$(stat_of vm-nru-grande swap-in)/$(stat_of vm-nru-grande swap-out)"
check VM-NRU-3b "vitimas = oraculo" "4,7,1,2,8,7,8,2,5,1,8,3,1,2,5,5,6,4,3,1" "$(victims vm-nru-grande)"

# ---- CLOCK
run vm-clock-ws $VMARGS --pframes 4 --threshold 1 --vm CLOCK --scen testes/vm/clock_ws.csv
run vm-fifo-ws $VMARGS --pframes 4 --threshold 1 --vm FIFO --scen testes/vm/clock_ws.csv
check VM-CLOCK-1 "Segunda oportunidade: menos faltas que FIFO" "CLOCK=5,FIFO=7 vit=1,2" "CLOCK=$(stat_of vm-clock-ws faults),FIFO=$(stat_of vm-fifo-ws faults) vit=$(victims vm-clock-ws)"
run vm-clock-hot $VMARGS --pframes 4 --threshold 1 --vm CLOCK --scen testes/vm/hot_scan.csv
check VM-CLOCK-2 "Todos os bits a 1: CLOCK comporta-se como FIFO" "$(victims vm-fifo-hot)" "$(victims vm-clock-hot)"
run vm-clock-grande $VMARGS --pframes 5 --threshold 2 --vm CLOCK --scen testes/vm/grande.csv
check VM-CLOCK-3 "Sequencia grande = oraculo (faltas/in/out)" "20/12/12" "$(stat_of vm-clock-grande faults)/$(stat_of vm-clock-grande swap-in)/$(stat_of vm-clock-grande swap-out)"
check VM-CLOCK-3b "vitimas = oraculo" "1,4,2,8,5,7,6,2,3,8,4,1,6,2,5,3,4" "$(victims vm-clock-grande)"
run vm-clock-lugar $VMARGS --pframes 4 --threshold 1 --vm CLOCK --scen testes/vm/clock_lugar.csv
check VM-CLOCK-4 "Pagina nova no lugar da vitima, ponteiro avanca" "f=8 vit=2,1,4,2,3" "f=$(stat_of vm-clock-lugar faults) vit=$(victims vm-clock-lugar)"

# ---- RANDOM
run vm-random-a $VMARGS --pframes 5 --threshold 2 --vm RANDOM --seed 7 --scen testes/vm/grande.csv
run vm-random-b $VMARGS --pframes 5 --threshold 2 --vm RANDOM --seed 7 --scen testes/vm/grande.csv
check VM-RAND-1 "Mesma seed -> mesmas vitimas (reprodutivel)" "$(victims vm-random-a)" "$(victims vm-random-b)"
distinct=""; minf=99
for s in 1 2 3 4 5; do
    run vm-random-loop-s$s $VMARGS --pframes 4 --threshold 1 --vm RANDOM --seed $s --scen testes/vm/loop.csv
    distinct="$distinct
$(victims vm-random-loop-s$s)"
    f=$(stat_of vm-random-loop-s$s faults); [ "$f" -lt "$minf" ] && minf=$f
done
nd=$(echo "$distinct" | sed '/^$/d' | sort -u | wc -l | tr -d ' ')
check VM-RAND-2 "Seeds 1..5 no ciclo: escolhas diferentes" "mais de 1" "$([ "$nd" -gt 1 ] && echo 'mais de 1' || echo "$nd")"
check VM-RAND-2b "...e pelo menos uma seed evita o pior caso do LRU (20)" "sim" "$([ "$minf" -lt 20 ] && echo sim || echo "nao ($minf)")"
check VM-RAND-3 "Cada vitima estava residente em memoria" "SIM" "$(victims_resident vm-random-a)"
fi

# ==================================================================== SCHED
if [ "$WHAT" = all ] || [ "$WHAT" = sched ]; then
section "ESCALONAMENTO (aplicacoes arrancam desfasadas: A, depois B, ...)"
S=testes/sched

# ---- FIFO
run sch-fifo-convoy --sched FIFO --stagger 30 --scen $S/A800.csv --scen $S/B100.csv --scen $S/C100.csv
check SCH-FIFO-1 "1 core: ordem de chegada, curtos esperam (efeito comboio)" "A800,B100,C100" "$(finish_order sch-fifo-convoy)"
run sch-fifo-2cores --sched FIFO --cores 2 --stagger 30 --scen $S/L1000.csv --scen $S/M400.csv --scen $S/S200a.csv --scen $S/S200b.csv
check SCH-FIFO-2 "2 cores: L1000 ocupa um core, os outros seguem no 2.o" "M400,S200a,S200b,L1000" "$(finish_order sch-fifo-2cores)"
run sch-fifo-io --sched FIFO --stagger 30 --scen $S/IO.csv --scen $S/B500.csv
check SCH-FIFO-3 "E/S: B500 usa o CPU enquanto IO esta bloqueado" "B500,IO" "$(finish_order sch-fifo-io)"

# ---- RR
run sch-rr-convoy --sched RR --slice 100 --stagger 30 --scen $S/A800.csv --scen $S/B100.csv --scen $S/C100.csv
check SCH-RR-1 "Mesmo input do FIFO-1: os curtos terminam primeiro" "B100,C100,A800" "$(finish_order sch-rr-convoy)"
run sch-rr-turns --sched RR --slice 100 --stagger 20 --scen $S/E300a.csv --scen $S/E300b.csv --scen $S/E300c.csv
check SCH-RR-2 "3 x 300 ms, fatia 100 ms: alternancia circular" "E300a,E300b,E300c,E300a,E300b,E300c,E300a,E300b,E300c" "$(dispatch_seq sch-rr-turns)"
run sch-rr-2cores --sched RR --slice 100 --cores 2 --stagger 30 --scen $S/P400a.csv --scen $S/P400b.csv --scen $S/P400c.csv
pa=$(pid_of sch-rr-2cores P400a)
mig=$(grep -a "EXECUTA pid=$pa " "$(olog sch-rr-2cores)" | sed 's/.*\]\[\(CORE[0-9]\)\].*/\1/' | sort -u | wc -l | tr -d ' ')
busy=$(grep -a "CORE.*stats" "$(olog sch-rr-2cores)" | sed 's/.*ocupado=\([0-9]*\).*/\1/' | paste -sd, -)
check SCH-RR-3 "3 apps em 2 cores: tempo dividido, P400a muda de core" "600,600 migra=sim" "$busy migra=$([ "$mig" -ge 2 ] && echo sim || echo nao)"

# ---- MLFQ
run sch-mlfq-demote --sched MLFQ --scen $S/CPU1200.csv
d=$(grep -a "\[MLFQ\]" "$(olog sch-mlfq-demote)" | grep -o "DESCE para o nivel [0-9]\|fica no ultimo nivel" | head -3 | sed 's/DESCE para o nivel /N/; s/fica no ultimo nivel/N2(RR)/' | paste -sd, -)
check SCH-MLFQ-1 "CPU-bound gasta os quanta e desce de nivel" "N1,N2,N2(RR)" "$d"
run sch-mlfq-inter --sched MLFQ --stagger 400 --scen $S/CPU1500.csv --scen $S/INTER.csv
run sch-fifo-inter --sched FIFO --stagger 400 --scen $S/CPU1500.csv --scen $S/INTER.csv
pi=$(pid_of sch-mlfq-inter INTER)
dem=$(grep -a "pid=$pi .*DESCE" "$(olog sch-mlfq-inter)" | wc -l | tr -d ' ')
pre=$(grep -a "preempcao por prioridade" "$(olog sch-mlfq-inter)" | wc -l | tr -d ' ')
check SCH-MLFQ-2 "Interativo fica no nivel 0 e interrompe o CPU-bound" "desce=0 preempcoes=sim" "desce=$dem preempcoes=$([ "$pre" -gt 0 ] && echo sim || echo nao)"
check SCH-MLFQ-2b "INTER termina antes no MLFQ do que no FIFO" "sim" "$([ "$(finish_time sch-mlfq-inter INTER)" -lt "$(finish_time sch-fifo-inter INTER)" ] && echo sim || echo nao)"
echo "           (INTER terminou: MLFQ t=$(finish_time sch-mlfq-inter INTER) ms, FIFO t=$(finish_time sch-fifo-inter INTER) ms)"
run sch-mlfq-boost --sched MLFQ --boost 800 --scen $S/CPU2500.csv --scen $S/CPU1500.csv
nb=$(grep -a "BOOST #" "$(olog sch-mlfq-boost)" | wc -l | tr -d ' ')
n1=$(grep -a "DESCE para o nivel 1" "$(olog sch-mlfq-boost)" | wc -l | tr -d ' ')
check SCH-MLFQ-3 "Boost periodico (800 ms): voltam ao nivel 0 e descem de novo" "boost=sim redescem=sim" "boost=$([ "$nb" -ge 1 ] && echo sim || echo nao) redescem=$([ "$n1" -gt 2 ] && echo sim || echo nao)"
fi

# ===================================================================== CONC
if [ "$WHAT" = all ] || [ "$WHAT" = conc ]; then
section "CONCORRENCIA (threads, varios cores, varias aplicacoes)"
C=testes/conc

span() {   # tempo entre o 1.o pedido RUN e o ultimo fim de burst
    awk '/pede RUN/ && !s {gsub(/\[|ms\]/," "); s=$1} /burst terminado/ {gsub(/\[|ms\]/," "); e=$1} END {print e-s}' "$(olog "$1")"
}
for n in 1 2 4; do
    run conc-speed-$n --sched FIFO --cores $n --scen $C/cpu400.csv --scen $C/cpu400.csv --scen $C/cpu400.csv --scen $C/cpu400.csv
done
t1=$(span conc-speed-1); t2=$(span conc-speed-2); t4=$(span conc-speed-4)
check CONC-1 "4 x 400 ms: tempo total com 1/2/4 cores (~1600/800/400)" "1c>2c>4c" "$([ "$t1" -gt $((t2 * 17 / 10)) ] && [ "$t2" -gt $((t4 * 16 / 10)) ] && echo '1c>2c>4c' || echo 'nao')"
echo "           (tempo total: 1 core=$t1 ms, 2 cores=$t2 ms, 4 cores=$t4 ms)"

L=$(olog conc-speed-2)
th=$(grep -a -c "thread core_worker iniciada\|thread command_worker iniciada\|thread block_worker iniciada" "$L")
check CONC-2 "2 cores: threads lancadas (2 core + command + block)" "4" "$th"
par=$(awk '/EXECUTA/ { match($0,/\]\[CORE[0-9]+\]/); c=substr($0,RSTART+2,RLENGTH-3); seen[c]=1 }
           /burst terminado/ && !done { done=1; n=0; for (k in seen) n++; print (n>=2 ? "sim" : "nao") }' "$L")
check CONC-2b "Dois bursts em execucao ao mesmo tempo (CORE0 e CORE1)" "sim" "$par"

ok=0; tot=0; bad=""
for sch in FIFO RR MLFQ; do
    for vm in FIFO RANDOM LRU NRU CLOCK; do
        n=conc-$sch-$vm
        run $n --cores 2 --sched $sch --slice 100 --vm $vm --vpages 10 --pframes 6 --threshold 2 --scen $C/app1.csv --scen $C/app2.csv --scen $C/app3.csv
        tot=$((tot + 1))
        fin=$(grep -a -c "finished at time" "$(alog $n)")
        acc=$(stat_of $n accesses)
        err=$(grep -a -c "ERROR" "$(olog $n)")
        res=$(victims_resident $n)
        if [ "$fin" = 3 ] && [ "$acc" = 47 ] && [ "$err" = 0 ] && [ "$res" = SIM ]; then ok=$((ok + 1)); else bad="$bad $sch/$vm"; fi
    done
done
check CONC-3 "Todas as combinacoes escalonador x VM, 3 apps, 2 cores" "15/15" "$ok/$tot$bad"
fi

# ------------------------------------------------- muitas aplicacoes, 4 cores
if [ "$WHAT" = all ] || [ "$WHAT" = conc ] || [ "$WHAT" = multi ]; then
section "MUITAS APLICACOES EM 4 CORES (cada processo tem o seu PID)"
C=testes/conc
multi() {   # multi ID NOME NAPPS CPU_TOTAL_MS
    id="$1"; n="$2"; N="$3"; cpu="$4"; O=$(olog "$n"); A=$(alog "$n")
    fin=$(grep -a -c "finished at time" "$A")
    papps=$(grep -a "finished at time" "$A" | sed 's/.*(PID \([0-9]*\)).*/\1/' | sort -u)
    pos=$(grep -a "pede RUN" "$O" | sed 's/.*pid=\([0-9]*\) .*/\1/' | sort -u)
    nd=$(echo "$papps" | sed '/^$/d' | wc -l | tr -d ' ')
    same=$([ "$papps" = "$pos" ] && echo sim || echo nao)
    check "$id" "$N apps terminam, $N PIDs diferentes (apps = ossim)" "fim=$N pids=$N iguais=sim" "fim=$fin pids=$nd iguais=$same"
    cores=$(grep -a "CORE.*stats" "$O" | grep -v -c "ocupado=0 ms")
    busy=$(grep -a "CORE.*stats" "$O" | sed 's/.*ocupado=\([0-9]*\).*/\1/' | awk '{t+=$1} END {print t}')
    check "$id-b" "4 cores usados; CPU executado = CPU pedido" "cores=4 cpu=$cpu" "cores=$cores cpu=$busy"
    par=$(awk '/EXECUTA/ { match($0,/\]\[CORE[0-9]+\]/); c=substr($0,RSTART+2,RLENGTH-3); seen[c]=1 }
               /burst terminado/ && !d { d=1; k=0; for (x in seen) k++; print k }' "$O")
    err=$(grep -a -c "ERROR" "$O")
    check "$id-c" "4 bursts em paralelo antes do 1.o fim; sem erros" "paralelo=4 erros=0" "paralelo=$par erros=$err"
}
# 6 aplicacoes (cada ficheiro 2 vezes: mesmo input, processos diferentes) - CPU pedido 2x(800+400+1000)
run multi-6 --cores 4 --sched RR --slice 100 --vm LRU --vpages 10 --pframes 12 --threshold 2 \
    --scen $C/app1.csv --scen $C/app2.csv --scen $C/app3.csv --scen $C/app1.csv --scen $C/app2.csv --scen $C/app3.csv
multi MULTI-6 multi-6 6 4400
# 8 aplicacoes - CPU pedido 2x(800+400+1000+400)
run multi-8 --cores 4 --sched MLFQ --vm CLOCK --vpages 10 --pframes 12 --threshold 2 \
    --scen $C/app1.csv --scen $C/app2.csv --scen $C/app3.csv --scen $C/cpu400.csv \
    --scen $C/app1.csv --scen $C/app2.csv --scen $C/app3.csv --scen $C/cpu400.csv
multi MULTI-8 multi-8 8 5200
fi

printf "\nResultado: %d PASS, %d FAIL  (logs em %s/)\n" "$NPASS" "$NFAIL" "$LOGDIR"
[ "$NFAIL" -eq 0 ]
