# The adapter's programs

`android/app/src/main/assets/fpvos/` holds these two assembled. After changing a source, rebuild with mipsel binutils:

```sh
for n in stream dispatch; do
  mipsel-linux-gnu-as -EL -march=mips32r2 -mips16 -mmips16e2 ar_txtest_$n.S -o $n.o
  mipsel-linux-gnu-ld -EL -Ttext=0x80000230 -e 0x80000230 $n.o -o $n.elf
  mipsel-linux-gnu-objcopy -O binary -j .text $n.elf $n.bin
done
cp stream.bin ../../../android/app/src/main/assets/fpvos/stream2nb.bin
cp dispatch.bin ../../../android/app/src/main/assets/fpvos/dispatch.bin
```
