"""Check recorded view animation calls against the packaged VR framework."""

import json
from pathlib import Path
import sys
import zipfile

dex = Path(__file__).resolve().parents[2] / 'tools' / 'dex'
sys.path.insert(0, str(dex))
from framework_census import resolve, surface

# Both translation constructors are needed even though the census predates
# the YouTube VR crash. Keep these cases when the baseline is regenerated.
required = {
    'M android/view/animation/TranslateAnimation-><init>:(FFFF)V',
    'M android/view/animation/TranslateAnimation-><init>:(IFIFIFIF)V',
}
titles = json.loads((dex / 'framework_baseline.json').read_text(encoding='utf-8'))['titles']
for title in titles.values():
    for gap in title['gaps']:
        owner = gap[2:].split('->')[0]
        if owner.startswith('android/view/animation/') or (
                owner in ('android/view/View', 'android/widget/ImageView')
                and 'Animation' in gap and 'WindowInsets' not in gap):
            required.add(gap)

with zipfile.ZipFile(sys.argv[1]) as jar:
    classes = {name[:-6]: surface(jar.read(name)) for name in jar.namelist()
               if name.startswith(('android/view/', 'android/widget/', 'android/animation/'))
               and name.endswith('.class')}

missing = []
for gap in sorted(required):
    owner, _, member = gap[2:].partition('->')
    if owner not in classes or not classes[owner]['flags'] & 1:
        missing.append(gap)
    elif member:
        kind = 'methods' if gap.startswith('M ') else 'fields'
        signature = tuple(member.split(':', 1))
        provider = resolve(owner, signature, kind, classes)
        if not provider or not classes[provider][kind][signature] & 0x5:  # public or protected
            missing.append(gap)
if missing:
    sys.exit('Missing view animation API:\n' + '\n'.join(missing))
print(f'Checked {len(required)} view animation API references')
