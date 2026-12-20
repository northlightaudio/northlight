# Test media

Small, deliberately made files for tests that need a real encoder's output. Each is
3 seconds at 44.1 kHz of single-sample clicks (0.9) every 22050 samples, from sample
22050 on; in the stereo file the right channel's clicks are 300 samples later.
Regenerate with ffmpeg (libmp3lame):

```powershell
$L = "if(eq(mod(n\,22050)\,0)*gt(n\,0)\,0.9\,0)"
$R = "if(eq(mod(n-300\,22050)\,0)*gt(n\,300)\,0.9\,0)"
ffmpeg -f lavfi -i "aevalsrc='$L|$R':s=44100:d=3" -c:a libmp3lame -b:a 128k clicks-stereo-cbr.mp3
ffmpeg -f lavfi -i "aevalsrc='$L':s=44100:d=3" -c:a libmp3lame -q:a 7 clicks-mono-vbr.mp3
ffmpeg -f lavfi -i "aevalsrc='$L':s=44100:d=3" -c:a libmp3lame -b:a 64k -write_xing 0 clicks-mono-untagged.mp3
```

`clicks-mono-untagged.mp3` has no Xing/LAME header, so its length comes from a
scan and its encoder delay cannot be trimmed.
