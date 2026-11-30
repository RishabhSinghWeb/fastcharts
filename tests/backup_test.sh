#!/bin/sh
# backup_test.sh - backup rotation: the newest N are kept, then the newest of each of the M hours before them;
# crash saves are never pruned. `make uitest` runs it with XDG_DATA_HOME/XDG_CONFIG_HOME inside build/.
set -e
dir="$XDG_DATA_HOME/fastchart/backups"
mkdir -p "$dir" build
rm -f "$dir"/bt_*
# 30 old backups, one every 20 minutes from 00:00 to 09:40, and a crash save
i=0
while [ $i -lt 30 ]; do
    m=$((i * 20))
    printf 'fastchart 1\n' > "$dir/$(printf 'bt_2020-01-01_%02d-%02d-00.fchart' $((m / 60)) $((m % 60)))"
    i=$((i + 1))
done
echo x > "$dir/bt_2020-01-01_00-00-00_crash.fchart"
cat > build/backup_test.txt <<EOF
wait 3
save build/bt.fchart
dclick 100 100
type kept
key enter
backup
quit
EOF
./fastchart -gpu default -size 800,600 -script build/backup_test.txt -backup-keep 10 -backup-hours 3 > /dev/null
fail() { echo "backup_test: FAIL: $1"; ls "$dir"; exit 1; }
n=$(ls "$dir" | grep -c '^bt_....-..-.._..-..-..\.fchart$')
[ "$n" = 13 ] || fail "expected 13 rotated backups (10 newest + 3 hourly), found $n"
for keep in 09-40 07-00 06-40 05-40 04-40; do
    [ -f "$dir/bt_2020-01-01_$keep-00.fchart" ] || fail "missing $keep"
done
for gone in 06-20 05-00 03-40 00-00; do
    [ ! -f "$dir/bt_2020-01-01_$gone-00.fchart" ] || fail "should be pruned: $gone"
done
[ -f "$dir/bt_2020-01-01_00-00-00_crash.fchart" ] || fail "crash save was pruned"
newest=$(ls "$dir" | grep '^bt_20[3-9]\|^bt_202[1-9]' | head -1)
grep -q 'text="kept"' "$dir/$newest" || fail "new backup $newest lacks the edit"
echo "backup_test: ok"
