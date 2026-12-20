import pickle,bisect,sys
F=pickle.load(open('index.pkl','rb'))['funcs']
S=sorted(F)
def owner(a):
    c=[s for s in S[max(0,bisect.bisect_right(S,a)-3000):bisect.bisect_right(S,a)] if F[s]['lo']<=a-1<=F[s]['hi']]
    return min(c,key=lambda s:F[s]['hi']-F[s]['lo']) if c else None
if __name__=='__main__':
    for a in sys.argv[1:]:
        o=owner(int(a,16)); print(a,'->',hex(o) if o else None, F[o]['n'] if o else '')
