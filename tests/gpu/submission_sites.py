"""Check the reviewed list of synchronization entrances, even for inactive #if branches.

Lexical tripwire, not a C++ parser. Dynamic tests separately reconcile the actual
process-wide Vulkan calls. No machine-specific paths or line numbers in the contract.
"""
import argparse
from pathlib import Path
import re
import xml.etree.ElementTree as ET

ROOT=Path(__file__).resolve().parents[2]
SITES=Path(__file__).with_name("submission-sites.txt")
EXT={".cpp",".h",".hpp",".c",".cc",".cxx",".inl",".ixx"}
TRIVIA=re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"',re.S)
API=re.compile(r'\b(?:PFN_)?((?:vk|xr|Px)[A-Z]\w*)\b|(?:\b)(VK_QUERY_RESULT_WAIT_BIT)\b')
HOST=re.compile(r'\b(wait(?:_for|_until)?|join|SDL_Delay\w*|SDL_Wait\w*|sleep_for|sleep_until|Waitfor\w+|WaitFor\w+|GetOverlappedResult|CancelIoEx|PeekNamedPipe|simulate|fetchResults|'
                r'try_acquire_until|queueCall|driverWait|drain|idle|finishQueue|immediateFor|immediate|'
                r'lockQueue|unlockQueue|submit|submit2|waitForSubmission|pollRetirement)\s*\('
                r'|(?:\.|->)\s*(acquire|query)\s*\('
                r'|\b((?:pending|result)\.get|(?:gpu|device|vk)(?:\.|->)finish)\s*\('
                r'|(?:\.|->)\s*(queueMutex|producerMutex)\b|\b(queueMutex|QueueGuard)\b')
PX=re.compile(r'\b(submit2|waitForSubmission|pollRetirement|lockQueue|unlockQueue|waitForState|wait|sleep)\s*\('
              r'|\b(QueueGuard)\b|\b(ctx\.submit)\s*\(')


def vulkan(path):
    commands=ET.parse(path).findall("./commands/command")
    names=set()
    for item in commands:
        name=item.findtext("proto/name")
        if not name:
            continue
        kinds={p.text for p in item.findall("./param/type")}
        if (kinds & {"VkFence","VkQueue"} or name.startswith(("vkWait","vkQueue","vkAcquireNextImage",
                "vkGetSemaphoreCounter","vkDeviceWait","vkSignalSemaphore","vkGetQueryPoolResults",
                "vkCreateSemaphore","vkDestroySemaphore","vkImportSemaphore","vkGetFence"))):
            names.add(name)
    names.update(c.get("name") for c in commands if c.get("alias") in names)
    if not {"vkQueueSubmit","vkQueueSubmit2","vkQueueSubmit2KHR","vkDeviceWaitIdle","vkWaitSemaphores"} <= names:
        raise ValueError("Missing commands in Vulkan registry")
    return names


def locate(text, names, group):
    # Ignore literals and comments, including
    # the name strings used by logging. Also guard loaded PFN types.
    # Keep the line count stable, including inside a block comment.
    clean=TRIVIA.sub(lambda m:" "+"\n"*m[0].count("\n"),text)
    hits=[]
    for m in API.finditer(clean):
        name=m[1] or m[2]
        if (name in names or m[2] or name.startswith(("xrWait","xrBeginFrame","xrEndFrame",
            "xrAcquireSwapchainImage","xrReleaseSwapchainImage")) or
            (group=="src" and name.startswith("Px") and "Vulkan" in name and
             clean[m.end():].lstrip().startswith("("))):
            hits.append((m.start(),m[0]))
    if group=="src" or group=="px":
        for m in (HOST if group=="src" else PX).finditer(clean):
            hits.append((m.start(),next(k for k in m.groups() if k)))
        if group=="src":
            for m in re.finditer(r"(?<![.>:\w])finish\s*\(\s*done\b",clean):
                hits.append((m.start(),"finish"))
    for offset,token in sorted(hits):
        yield clean.count("\n",0,offset)+1,token


def scan(deps,registry,*,without_solver=False):
    names=vulkan(registry)
    result={}
    roots = [("src",ROOT/"src")]
    if not without_solver:
        roots.append(("px",deps/"px/physx/source"))
    for key,base in roots:
        paths=sorted(base.rglob("*"))
        if not paths:
            raise ValueError(f"Missing {base}")
        for path in paths:
            if path.suffix not in EXT or not path.is_file():
                continue
            relative=path.relative_to(base)
            label=key+"/"+relative.as_posix()
            text=path.read_text(encoding="utf-8-sig",errors="replace")
            if key=="px" and not relative.as_posix().startswith("vulkan/"):
                if "vk" not in text and "VK_QUERY_RESULT_WAIT_BIT" not in text:
                    continue
                scope="native"
            else:
                scope=key
            sites=list(locate(text,names,scope))
            if sites:
                result[label]=sites
    return result


def labels(sites):
    # Keep the order within a file, compress only consecutive repetitions.
    result=[]
    for _,token in sites:
        if result and result[-1][0]==token:
            result[-1][1]+=1
        else:
            result.append([token,1])
    return " ".join(t if n==1 else f"{t}*{n}" for t,n in result)


def reviewed(document):
    result={}
    for line in document.splitlines():
        if not line.startswith("| `"):
            continue
        path,operations,notes=(s.strip() for s in line.strip("|").split("|"))
        name=path.strip("`")
        if not name or name in result or not operations.strip("`") or not notes:
            raise ValueError("Invalid or repeated submission review "+line)
        result[name]=operations.strip("`")
    if not result:
        raise ValueError("Empty submission review")
    return result


def verify(actual,expected):
    errors=[]
    for key in sorted(actual.keys()|expected.keys()):
        seen=labels(actual.get(key,[]))
        if seen!=expected.get(key,""):
            listing=" ".join(f"{t}:{n}" for n,t in actual.get(key,[]))
            errors.append(f"{key}\n  expected {expected.get(key,'-')}\n  current  {listing}")
    if errors:
        raise ValueError("Review changed synchronization sites before updating "+SITES.name+"\n"+"\n".join(errors))


def main():
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--deps",type=Path,required=True)
    cli.add_argument("--registry",type=Path,required=True)
    cli.add_argument("--list",action="store_true",help="Show current file and line for every reviewed token")
    cli.add_argument("--without-solver",action="store_true",help="Audit all engine sources with no PhysX SDK tree")
    args=cli.parse_args()
    records=scan(args.deps,args.registry,without_solver=args.without_solver)
    if args.list:
        for key,rows in records.items():
            for number,entry in rows:
                print(f"{key}:{number} {entry}")
    expected=reviewed(SITES.read_text(encoding="utf8"))
    if args.without_solver:
        expected={key:value for key,value in expected.items() if not key.startswith("px/")}
    verify(records,expected)
    print("Verified",sum(len(v) for v in records.values()),"tokens in",len(records),"files")


if __name__=="__main__":
    main()
