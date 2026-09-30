#!/usr/bin/env bash
# 增量重建的场景验证：改动/新增/删除/外部输入变化，并与全量构建逐条对照
set -e
cd "$(cd "$(dirname "$0")/.." && pwd)"

EXE=./prefab_preview_c++.exe
SRC="G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab"
T=tests/out/incr
R=$T/root
I=$T/i.pbi
F=$T/full.pbi

rm -rf "$T"
mkdir -p "$R/Public" "$R/PublicPanelSymbol" "$R/Achievement"
cp "$SRC/Public/PanelLeftBag.prefab" "$R/Public/"
cp "$SRC/Public/PanelBlackScreen.prefab" "$R/Public/"
ls "$SRC/Achievement" | grep -i '\.prefab$' | head -6 | while read -r f; do cp "$SRC/Achievement/$f" "$R/Achievement/"; done

report() { python -c "import json,sys; d=json.load(sys.stdin); print('   analyzed=%d reused=%d removed=%d total=%d aux=%s wrote=%s incr=%s'%(d['analyzed'],d['reused'],d['removed'],d['total_prefabs'],d['aux_changed'],d['wrote_index'],d['incremental']))"; }

echo "[1] 首次构建（无基线 → 全量）"
$EXE search --build-index --prefab-root "$R" --out "$I" | report
echo "[2] 无变化"
$EXE search --build-index --prefab-root "$R" --out "$I" | report
echo "[3] 改一个 prefab"
printf '\n   \n' >> "$R/Achievement/PanelAchievementAward.prefab"
$EXE search --build-index --prefab-root "$R" --out "$I" | report
echo "[4] 删一个 prefab"
rm "$R/Achievement/PanelAchievementList.prefab"
$EXE search --build-index --prefab-root "$R" --out "$I" | report
echo "[5] 新增一个 prefab"
cp "$SRC/Achievement/PanelAchievementList.prefab" "$R/Public/NewlyAddedPanel.prefab"
$EXE search --build-index --prefab-root "$R" --out "$I" | report
echo "[6] 外部输入签名变化（篡改基线里的 Tab 哈希）"
python -c "
import struct
d=bytearray(open('$I','rb').read())
d[72:80]=struct.pack('<Q',0xDEADBEEF12345678)
open('$T/tampered.pbi','wb').write(bytes(d))
"
cp "$T/tampered.pbi" "$I"
$EXE search --build-index --prefab-root "$R" --out "$I" | report
echo "[7] 内容变了但 mtime 被还原（只有文件大小能发现）"
python - "$R/Public/PanelBlackScreen.prefab" <<'PY'
import os, sys
p = sys.argv[1]
st = os.stat(p)
with open(p, 'ab') as f:
    f.write(b'\n   \n')
os.utime(p, ns=(st.st_atime_ns, st.st_mtime_ns))   # 把 mtime 还原成改动前的值
print('   原大小 %d → 现大小 %d，mtime 已还原' % (st.st_size, os.stat(p).st_size))
PY
$EXE search --build-index --prefab-root "$R" --out "$I" | report
echo "[8] 与全量构建对照"
$EXE search --build-index --prefab-root "$R" --out "$F" --full | report
$EXE search --index "$I" --export-json --out "$T/inc.json" >/dev/null
$EXE search --index "$F" --export-json --out "$T/full.json" >/dev/null
python - "$T/inc.json" "$T/full.json" <<'PY'
import json, sys
a=json.load(open(sys.argv[1], encoding='utf-8'))
b=json.load(open(sys.argv[2], encoding='utf-8'))
o=[]
def d(pa,x,y):
    if type(x)!=type(y): o.append((pa,'类型')); return
    if isinstance(x,dict):
        for k in sorted(set(x)|set(y)):
            if k in x and k in y: d(pa+'/'+k,x[k],y[k])
            else: o.append((pa+'/'+k,'键不一致'))
    elif isinstance(x,list):
        if len(x)!=len(y): o.append((pa,'长度 %d/%d'%(len(x),len(y))))
        for i,(u,v) in enumerate(zip(x,y)): d('%s[%d]'%(pa,i),u,v)
    elif x!=y and pa!='/generated_at': o.append((pa,'%r/%r'%(x,y)))
d('',a,b)
print('   条目数 增量=%d 全量=%d；顺序一致=%s；逐字段差异=%d'
      % (len(a['items']), len(b['items']),
         [i['rel_path'] for i in a['items']]==[i['rel_path'] for i in b['items']], len(o)))
for p in o[:10]: print('    ', p)
PY