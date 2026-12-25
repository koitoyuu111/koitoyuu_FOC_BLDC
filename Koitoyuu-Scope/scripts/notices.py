"""Generate an attribution inventory from a locked Windows Cargo graph."""
import json
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
target = sys.argv[1] if len(sys.argv)>1 else 'x86_64-pc-windows-gnu'
meta = json.loads(subprocess.check_output([
    'cargo','metadata','--format-version','1','--locked','--manifest-path',
    str(root/'src-tauri/Cargo.toml'),'--filter-platform',target
]))
packages = sorted((p for p in meta['packages'] if p['source']), key=lambda p:(p['name'],p['version']))
folders = {p['name']: Path(p['manifest_path']).parent for p in packages}
def text(p):
    return p.read_text(encoding='utf-8-sig').strip()

def notices(p):
    name=p['name']
    folder=Path(p['manifest_path']).parent
    if name in ('webview2-com','webview2-com-sys','webview2-com-macros'):
        # https://github.com/wravery/webview2-rs/blob/main/LICENSE
        return ['MIT License\n\nCopyright (c) 2021 Bill Avery\n\nPermission is hereby granted'+text(root/'LICENSE').split('Permission is hereby granted',1)[1]]
    if name=='alloc-stdlib':
        return [text(folders['alloc-no-stdlib']/'LICENSE')]
    if name=='selectors':
        return [text(folders['cssparser']/'LICENSE')]
    return [text(file) for file in sorted(folder.iterdir()) if file.is_file() and
            file.name.lower().startswith(('license','licence','notice','copying','copyright','unlicense'))]

header = [
    'Koitoyuu Scope - third party notices',
    'Cargo target: '+target,
    'Includes build-time dependencies. The package links below identify the original sources.',
    'Source code for the unmodified MPL-2.0 packages is available at each listed crates.io URL.',
    'Use the corresponding Cargo.lock to retrieve the same releases.',
    '',
    'WebView2Loader.dll, when present: Copyright Microsoft Corporation. All rights reserved.',
    'Microsoft.Web.WebView2 SDK: https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.3800.47',
    'WebView2 Rust bindings: https://github.com/wravery/webview2-rs/blob/main/LICENSE',
    '',
]
texts={}
for p in packages:
    refs=[]
    for notice in notices(p):
        idx=texts.setdefault(notice,len(texts)+1)
        refs.append('L'+str(idx))
    if not refs: raise ValueError('No bundled notice for '+p['name']+' - review this dependency')
    label=p['name']+' '+p['version']
    url='https://crates.io/crates/'+p['name']+'/'+p['version']
    header.append(label+'    '+(p['license'] or 'see license file')+'    '+', '.join(refs))
    header.append(url)
for notice,num in texts.items():
    header.extend(['','='*70,'L'+str(num),'',notice])
(root/'THIRD_PARTY_NOTICES.txt').write_text('\n'.join(header)+'\n',encoding='utf8',newline='\n')
print(len(packages),'package records,',len(texts),'distinct notice texts')
