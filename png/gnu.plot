THIS MAPPING DEPENDS ON THE HASHING IN awk!!!
Title 2:stdhash 3:agepos32 4:pos 5:agepos64 6:avx2m8 7:avx2m2 8:stdfind 9:age32 10:age64 11:avx2m1 12:avx2m4 13:perfect 14:simdavfwd 15:age16 16:oracle 17:agepos16 

STDHASH=2
STDFIND=8
AVX2M4=12
AVX2M8=6
PERFECT=13
POS=4
AGE64=10
AGEPOS64=5
AGE16=15
AGEPOS16=17
AGEPOS32=3
ORACLE=16

set style data histogram
set style histogram cluster gap 1
set style fill solid border -1
set boxwidth 0.9
set grid ytics

set terminal png size 384, 288

set yrange [0:550]

set output "png/std.intel.png"
plot "data/bypercent.intel" using STDHASH:xtic(1) title col, "" u STDFIND ti col
set output "png/avx.intel.png"
plot "data/bypercent.intel" using STDHASH:xtic(1) title col, "" u STDFIND ti col, "" u AVX2M8 ti col
set output "png/hash.intel.png"
plot "data/bypercent.intel" using STDHASH:xtic(1) title col, "" u PERFECT ti col, "" u AVX2M8 ti col
set output "png/filter.intel.png"
plot "data/bypercent.intel" using POS:xtic(1) title col, "" u AGE64 ti col, "" u AGEPOS16 ti col
set output "png/summary.intel.png"
plot "data/bypercent.intel" using STDHASH:xtic(1) ti col, "" u AGEPOS16 ti col, "" u ORACLE ti col

set yrange [0:70]

set output "png/std.amd.png"
plot "data/bypercent.amd" using STDHASH:xtic(1) title col, "" u STDFIND ti col
set output "png/avx.amd.png"
plot "data/bypercent.amd" using STDHASH:xtic(1) title col, "" u STDFIND ti col, "" u AVX2M8 ti col
set output "png/hash.amd.png"
plot "data/bypercent.amd" using STDHASH:xtic(1) title col, "" u PERFECT ti col, "" u AVX2M8 ti col
set output "png/filter.amd.png"
plot "data/bypercent.amd" using POS:xtic(1) title col, "" u AGE64 ti col, "" u AGEPOS16 ti col
set output "png/summary.amd.png"
plot "data/bypercent.amd" using STDHASH:xtic(1) ti col, "" u AGEPOS16 ti col, "" u ORACLE ti col

set xlabel "log(hsitory size)"
set ylabel "execution time/ns"

set yrange [0:1200]

set title "Intel 100% new by log(history size)"
set output "png/100.intel.png"
plot "data/100bysize.intel" using AGEPOS32:xtic(1) title col, "" u PERFECT ti col, "" u STDHASH ti col
set title "Intel 67% new by log(history size)"
set output "png/67.intel.png"
plot "data/67bysize.intel" using AGEPOS32:xtic(1) title col, "" u PERFECT ti col, "" u STDHASH ti col

set yrange [0:160]

set title "AMD 100% new by log(history size)"
set output "png/100.amd.png"
plot "data/100bysize.amd" using AGEPOS32:xtic(1) title col, "" u PERFECT ti col, "" u STDHASH ti col
set title "AMD 67% new by log(history size)"
set output "png/67.amd.png"
plot "data/67bysize.amd" using AGEPOS32:xtic(1) title col, "" u PERFECT ti col, "" u STDHASH ti col

