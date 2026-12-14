# Oraculo independente (Python) das regras de substituicao de paginas do ossim.
# Uso: python3 tools/vmref.py FRAMES THRESHOLD FIFO|LRU|NRU|CLOCK "1,2,-3,..."
# Serve para calcular os valores esperados usados no demo.sh, sem usar o codigo C.
# CLOCK e simulado a parte (clock_run), como no livro: um anel fixo com uma posicao
# por frame fisica; a pagina nova ocupa a frame (e o lugar) da vitima e o ponteiro
# avanca para a posicao seguinte. Nao usa a lista de ordem dos outros algoritmos.
import sys
def run(seq, frames, thr, algo):
    free=list(range(frames)); order=[]; pte={}  # vpn -> dict(pfn,present,dirty,valid)
    ctr=[0]; nru=[0]; last_index=[0]
    st=dict(acc=0,faults=0,sin=0,sout=0,victims=[])
    def upd(pfn):
        ctr[0]+=1
        for e in order:
            if e['pfn']==pfn: e['last']=ctr[0]; e['use']=1; return
        order.append(dict(pfn=pfn,last=ctr[0],use=1))
    def owner(pfn):
        for v,p in pte.items():
            if p['present'] and p['pfn']==pfn: return v
    def evict():
        n=len(order)
        if algo=='FIFO': i=0
        elif algo=='LRU': i=min(range(n),key=lambda k:order[k]['last'])
        elif algo=='NRU':
            i=min(range(n),key=lambda k:(2*order[k]['use']+pte[owner(order[k]['pfn'])]['dirty'],k))
        elif algo=='CLOCK':
            i=last_index[0]
            if i<0 or i>n-1: i=0
            while order[i]['use']:
                order[i]['use']=0; i=(i+1)%n
        e=order.pop(i)
        if algo=='CLOCK': last_index[0]= 0 if i>len(order)-1 else i
        v=owner(e['pfn']); p=pte[v]
        st['victims'].append(v)
        p['present']=0
        if p['dirty']: st['sout']+=1
        free.append(e['pfn'])
    for a in seq:
        w=a<0; v=abs(a)
        if algo=='NRU':
            if nru[0]==4:
                for e in order: e['use']=0
                nru[0]=0
            nru[0]+=1
        while len(free)<thr: evict()
        st['acc']+=1
        p=pte.get(v)
        if p and p['present']:
            upd(p['pfn'])
        else:
            st['faults']+=1
            pfn=free.pop(0)
            if p:  # em swap
                p['pfn']=pfn; p['dirty']=0; st['sin']+=1
            else:
                p=pte[v]=dict(pfn=pfn,dirty=1)
            p['present']=1
            upd(pfn)
        if w: p['dirty']=1
    return st
def clock_run(seq, frames, thr):
    # anel[f] = pagina na frame f (None = livre); uso[f] = bit R; hand = ponteiro
    anel=[None]*frames; uso=[0]*frames; hand=0
    free=list(range(frames))          # frames livres, a mais antiga primeiro (como no ossim)
    dirty={}; em_swap=set(); onde={}  # onde[pagina] = frame
    st=dict(acc=0,faults=0,sin=0,sout=0,victims=[])
    usadas=0                          # frames que ja entraram no anel (por ordem 0,1,2,...)
    for a in seq:
        w=a<0; v=abs(a)
        while len(free)<thr:
            n=usadas                  # o anel so tem as frames ja usadas
            if hand>=n: hand=0
            while anel[hand] is None or uso[hand]:
                if anel[hand] is not None: uso[hand]=0
                hand=(hand+1)%n
            vit=anel[hand]; anel[hand]=None; del onde[vit]
            st['victims'].append(vit)
            if dirty[vit]: st['sout']+=1; em_swap.add(vit)
            free.append(hand)
            hand=hand+1               # avanca; pode ficar = n (volta a 0 na proxima)
        st['acc']+=1
        if v in onde:
            uso[onde[v]]=1
        else:
            st['faults']+=1
            f=free.pop(0)
            usadas=max(usadas,f+1)
            if v in em_swap: st['sin']+=1; dirty[v]=0
            else: dirty[v]=1
            anel[f]=v; uso[f]=1; onde[v]=f
        if w: dirty[v]=1
    return st
if __name__=='__main__':
    seq=[int(x) for x in sys.argv[4].split(',')]
    F,T,A=int(sys.argv[1]),int(sys.argv[2]),sys.argv[3]
    print(clock_run(seq,F,T) if A=='CLOCK' else run(seq,F,T,A))
