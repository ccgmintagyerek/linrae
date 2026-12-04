
grep "CAT<10" data/rep_all.intel | grep median | tr -s ' ' | sed 's/BM_FINDER<\([a-z0-9_]*\), CAT<.*>>\/\([0-9]*\)_median \([0-9.]*\) ns.*/\1 \2 \3/' | tee data/percent.intel
cat data/percent.intel | awk '{col[$1]; row[$2]; val[$2,$1]=$3} END { printf "Title "; for (c in col) printf "%s ", c ; print "";  for (r in row) { printf "%s " , r; for (c in col) { printf "%s ", val[r,c] } print "" }}' | sort -g | tee data/bypercent.intel
cat data/rep_all.intel | grep "/100_median" | tr -s ' ' | sed 's/BM_FINDER<\([a-z0-9_]*\), CAT<\([0-9]*\)>>\/100_median \([0-9.]*\) ns.*/\1 \2 \3/' | tee data/100.intel
cat data/100.intel | awk '{col[$1]; row[$2]; val[$2,$1]=$3} END { printf "Title "; for (c in col) printf "%s ", c ; print "";  for (r in row) { printf "%s " , r; for (c in col) { printf "%s ", val[r,c] } print "" }}' | sort -g | tee data/100bysize.intel
cat data/rep_all.intel | grep "/67_median" | tr -s ' ' | sed 's/BM_FINDER<\([a-z0-9_]*\), CAT<\([0-9]*\)>>\/67_median \([0-9.]*\) ns.*/\1 \2 \3/' | tee data/67.intel
cat data/67.intel | awk '{col[$1]; row[$2]; val[$2,$1]=$3} END { printf "Title "; for (c in col) printf "%s ", c ; print "";  for (r in row) { printf "%s " , r; for (c in col) { printf "%s ", val[r,c] } print "" }}' | sort -g | tee data/67bysize.intel

grep "CAT<10" data/rep_all.amd | grep median | tr -s ' ' | sed 's/BM_FINDER<\([a-z0-9_]*\), CAT<.*>>\/\([0-9]*\)_median \([0-9.]*\) ns.*/\1 \2 \3/' | tee data/percent.amd
cat data/percent.amd | awk '{col[$1]; row[$2]; val[$2,$1]=$3} END { printf "Title "; for (c in col) printf "%s ", c ; print "";  for (r in row) { printf "%s " , r; for (c in col) { printf "%s ", val[r,c] } print "" }}' | sort -g | tee data/bypercent.amd
cat data/rep_all.amd | grep "/100_median" | tr -s ' ' | sed 's/BM_FINDER<\([a-z0-9_]*\), CAT<\([0-9]*\)>>\/100_median \([0-9.]*\) ns.*/\1 \2 \3/' | tee data/100.amd
cat data/100.amd | awk '{col[$1]; row[$2]; val[$2,$1]=$3} END { printf "Title "; for (c in col) printf "%s ", c ; print "";  for (r in row) { printf "%s " , r; for (c in col) { printf "%s ", val[r,c] } print "" }}' | sort -g | tee data/100bysize.amd
cat data/rep_all.amd | grep "/67_median" | tr -s ' ' | sed 's/BM_FINDER<\([a-z0-9_]*\), CAT<\([0-9]*\)>>\/67_median \([0-9.]*\) ns.*/\1 \2 \3/' | tee data/67.amd
cat data/67.amd | awk '{col[$1]; row[$2]; val[$2,$1]=$3} END { printf "Title "; for (c in col) printf "%s ", c ; print "";  for (r in row) { printf "%s " , r; for (c in col) { printf "%s ", val[r,c] } print "" }}' | sort -g | tee data/67bysize.amd

