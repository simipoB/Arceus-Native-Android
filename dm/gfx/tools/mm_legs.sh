# mm_legs.sh <worktree folder name in $PORTS_ROOT> "name:ENV ..." ... : every game, each leg with DM_GOLDEN_REPEAT=4, the Mali model of the last frame (G615 + G57), pictures vs the first leg
W=${PORTS_ROOT:?set PORTS_ROOT to the folder holding the worktrees}/$1; shift; T=$(cd "$(dirname "$0")" && pwd); G=$PORTS_ROOT/galar-re/new-renderer; R=/tmp/mm/legs; mkdir -p $R
games="pal:01008F6008C5E000:paldea-golden2:0100A3D008C5C000-field3-p4500.nxgold:1 arc:01001F5010DFA000:arceus-golden1:01001F5010DFA000-field-p5401.nxgold:1 gal:01008DB008C2C000:golden3:01008DB008C2C000-route4-p3391.nxgold:"
for gm in $games; do IFS=: read g id d f pk <<< "$gm"; [ -n "$ONLY" ] && [ "$ONLY" != "$g" ] && continue
  [ -n "$NOBUILD" ] || ( cd $W/dm/pc && bash build.sh GAME=$id gr > $R/build-$g.log 2>&1 ) || { echo "BUILD FAIL $g"; continue; }
  P=$W/dm/pc/out/pc-$id/golden_play_gr; first=
  for leg in "$@"; do n=${leg%%:*}; e=${leg#*:}; O=$R/$n/$g; rm -rf $O; mkdir -p $O
    env $e DM_GOLDEN_REPEAT=4 DM_GR_STATS=1 DM_NR_MM=$O DM_VK_ASYNC_PSO=0 ${pk:+DM_SPV_PAK=$G/$d/shaders.pak} $P $G/$d/$f $O/pic.png --quiet > $O/log.txt 2>&1 || echo "$g $n exit $?"
    python3 $T/mali_model.py $O --gpu G57MC2,G615MC6 --frame -1 --json $O/model > $O/report.md 2>&1 || tail -3 $O/report.md
    px=; [ -n "$first" ] && px=$(python3 -c "
import sys; sys.path.insert(0,'$W/dm/gfx/golden'); import golden_check as gc
a=gc.png_read('$first'); b=gc.png_read('$O/pic.png'); w,h,pa=a[0],a[1],a[2]; pb=b[2]; k=len(pa)//(w*h)
print('%.3f %% px' % (100.0*sum(1 for i in range(0,len(pa),k) if max(abs(pa[i+j]-pb[i+j]) for j in range(3))>2)/(w*h)))")
    [ -z "$first" ] && first=$O/pic.png
    python3 -c "
import json
for gpu in ('G615MC6','G57MC2'):
  d=json.load(open('$O/model.'+gpu+'.json')); c={k:(len(v),sum(x[0] for x in v)) for k,v in d['cand'].items()}
  print('%s %-10s %-8s %6.1f ms | ' % ('$g','$n',gpu,d['total_ms']) + '  '.join('%s %d/%.1f'%(k,n,s) for k,(n,s) in sorted(c.items()) if k in ('hazard_split','store_then_load','tile_local')) + ('  passes %d' % len(d['passes'])))"
    echo "   $g $n: ${px:-reference} $(grep -h 'DM_GR_SNAP:.*totals\|dispatches recorded before' $O/log.txt | tail -1 | cut -c1-120)"
  done; done
