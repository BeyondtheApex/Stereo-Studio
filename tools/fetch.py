"""Fetch locked sources in an out-of-source workspace. No local worktree switching."""
from pathlib import Path
import argparse
import concurrent.futures as cf,json,os,subprocess
root = Path(__file__).resolve().parents[1]
deps = Path(os.environ.get('FRAME_WORK',root.parent/'engine-work'))/'deps'
deps.mkdir(exist_ok=True,parents=True)
pins=json.loads((root/'dependencies.json').read_text(encoding='utf8'))
def checkout(item):
    name,(repo,sha)=item
    target=deps/name
    def git(*cmd, **kw):
        return subprocess.check_output(['git','-C',target,*cmd],text=True,**kw).strip()
    if not (target/'.git').is_dir():
        target.mkdir(parents=True,exist_ok=True)
        git('init','--quiet')
        git('remote','add','origin','https://github.com/'+repo+'.git')
    fresh=subprocess.run(['git','-C',target,'rev-parse','--verify','--quiet','HEAD'],capture_output=True).returncode!=0
    if name=='px':
        import physx_lock
        if fresh:
            git('fetch','--depth=1','--no-tags','--filter=blob:none','origin',sha)
            git('sparse-checkout','set','--cone','physx')
            git('switch','--no-track','-c',physx_lock.branch,sha)
        physx_lock.check(target)
    elif fresh:
        git('fetch','--depth=1','--no-tags','--filter=blob:none','origin',sha)
        if name=='json': git('sparse-checkout','set','--cone','single_include')
        git('checkout','--detach',sha)
    if git("rev-parse","HEAD")!=sha: raise ValueError(f"{target}: wrong revision, expected {sha}")
    if git("status","--porcelain","--untracked-files=no"): raise ValueError(f"{target}: modified tracked files")
    print("OK",name,sha,flush=True)
os.environ['GIT_LFS_SKIP_SMUDGE']='1'
if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    selected=parser.add_mutually_exclusive_group()
    selected.add_argument("--runtime-only",action="store_true",help="Only fetch standalone Runtime dependencies")
    selected.add_argument("--renderer-only",action="store_true",help="Only fetch standalone renderer dependencies")
    selected.add_argument("--renderer-control",action="store_true",help="Standalone renderer and local control transport")
    selected.add_argument("--without-physics",action="store_true",help="Full application excluding PhysX")
    args=parser.parse_args()
    names=("json",) if args.renderer_only else ("json","enki","entt","spsc") if args.runtime_only else pins
    if args.renderer_control:names=("json","spsc")
    if args.without_physics:names=[name for name in names if name!="px"]
    with cf.ThreadPoolExecutor(4) as pool:
        list(pool.map(checkout,((name,pins[name]) for name in names)))
