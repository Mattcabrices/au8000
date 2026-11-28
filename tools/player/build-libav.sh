#!/bin/sh
# Build a minimal static libav 12.1 (Samsung OSS drop 21_DTV_NikeL/libav.tar,
# sha256 47064230b072...) for the player. Usage: build-libav.sh arm|host
# Output: $HOME/au8000-player/out-<target>/{include,lib}. Runs in Arch WSL.
set -eu
T=${1:-arm}
Z=/mnt/c/AU8000/local/toolchains/zig-0.17.1/zig
W=$HOME/au8000-player
[ -d $W/libav ] || { mkdir -p $W; cd $W; tar -xf /mnt/c/AU8000/local/player-src/libav.tar; }
B=$W/build-$T; O=$W/out-$T
rm -rf $B; mkdir -p $B; cd $B
mkdir -p bin
case $T in
  arm)  ZT="-target arm-linux-musleabihf -mcpu=cortex_a15"; X="--enable-cross-compile --arch=arm --target-os=linux --enable-neon" ;;
  host) ZT="-target x86_64-linux-musl"; X="--disable-yasm" ;;
esac
# zig rejects GCC-style -march=armv7-a / -mcpu=cortex-a15 that configure adds: drop them.
cat > bin/cc <<CC
#!/bin/sh
for a; do shift; case "\$a" in -march=*|-mcpu=*|-mfpu=*) ;; *) set -- "\$@" "\$a" ;; esac; done
exec $Z cc $ZT -w -Wno-error=incompatible-function-pointer-types -Wno-error=int-conversion -Wno-error=implicit-function-declaration "\$@"
CC
printf '#!/bin/sh\nexec %s ar "$@"\n' "$Z" > bin/ar
printf '#!/bin/sh\nexec %s ranlib "$@"\n' "$Z" > bin/ranlib; chmod +x bin/*
$W/libav/configure --prefix=$O $X --cc=$B/bin/cc --ar=$B/bin/ar --nm="$Z nm" \
  --enable-static --disable-shared --disable-programs --disable-doc --disable-debug \
  --disable-everything --disable-network \
  --enable-avresample --enable-swscale \
  --enable-decoder=h264,hevc,mpeg4,mpeg2video,aac,aac_latm,mp3,mp2,ac3,eac3,flac,vorbis,opus,pcm_s16le \
  --enable-parser=h264,hevc,mpeg4video,mpegvideo,aac,aac_latm,mpegaudio,ac3,flac,vorbis,opus \
  --enable-demuxer=mov,matroska,mpegts,avi,mp3,aac,flac,ogg,wav,h264,hevc \
  --enable-protocol=file,pipe --enable-bsf=h264_mp4toannexb,aac_adtstoasc > configure.log 2>&1 || { tail -30 configure.log; exit 2; }
make -j8 > make.log 2>&1 || { grep -m10 -B2 -A6 "error" make.log; exit 2; }
make install > install.log 2>&1
ls -l $O/lib
