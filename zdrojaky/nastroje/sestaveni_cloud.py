import subprocess as S,os,shlex,glob
from concurrent.futures import ThreadPoolExecutor as T
B='/home/claude/b';C=B+'/esp32-core-3.3.10';K=B+'/esp32s3-libs';X=B+'/xtensa-esp-elf/bin/xtensa-esp32s3-elf-';O=B+'/out'
SK='/home/claude/src/hodiny'
os.makedirs(O,exist_ok=True)
S.run(f'cp /home/claude/src/nastroje/GxEPD2_290_GDEY029T71H.* {B}/GxEPD2-1.6.9/src/gdey/',shell=1,check=1)
open(O+'/file_opts','w').close();open(O+'/core_opts','w').write('-DARDUINO_CORE_BUILD')
L=C+'/libraries'
dirs=[C+'/cores/esp32',C+'/variants/esp32s3',SK]
libs=[L+'/'+n+'/src' for n in('SPI','Wire','WiFi','Network','WebServer','DNSServer','Preferences','FS','NetworkClientSecure','Hash','Update','AsyncUDP')if os.path.isdir(L+'/'+n+'/src')]+[B+'/GxEPD2-1.6.9/src',B+'/Adafruit-GFX-Library-master/src',B+'/Adafruit_BusIO-master']
inc=' '.join('-I'+d for d in dirs+libs)
common=f'''-DF_CPU=240000000L -DARDUINO=10819 -DARDUINO_ESP32S3_DEV -DARDUINO_ARCH_ESP32 -DARDUINO_BOARD="ESP32S3_DEV" -DARDUINO_VARIANT="esp32s3" -DARDUINO_PARTITION_app3M_fat9M_16MB -DARDUINO_HOST_OS="linux" -DARDUINO_FQBN="esp32s3" -DESP32=ESP32 -DCORE_DEBUG_LEVEL=0 -DARDUINO_RUNNING_CORE=1 -DARDUINO_EVENT_RUNNING_CORE=1 -DBOARD_HAS_PSRAM -DARDUINO_USB_MODE=1 -DARDUINO_USB_CDC_ON_BOOT=0 -DARDUINO_USB_MSC_ON_BOOT=0 -DARDUINO_USB_DFU_ON_BOOT=0'''.split()
common=[a.replace('"','\\"') if 0 else a for a in common]
pre=[f'@{K}/flags/defines','-I'+SK,'-iprefix',K+'/include/',f'@{K}/flags/includes',f'-I{K}/qio_opi/include']+inc.split()
def cc(a):
  src,core=a;e=src.rsplit('.',1)[1]
  o=O+'/'+src.replace(B,'').strip('/').replace('/','_')+'.o'
  if os.path.exists(o) and SK not in src: return o
  tool,fl={'c':('gcc','c_flags'),'cpp':('g++','cpp_flags'),'S':('gcc','S_flags')}[e]
  cmd=[X+tool,'-c']+(['-x','assembler-with-cpp'] if e=='S' else [])+[f'@{K}/flags/{fl}','-w' if SK not in src else '-Wall','-Os','-Werror=return-type']+common+pre+(['@'+O+'/core_opts'] if core else [])+[src,'-o',o]
  r=S.run(cmd,capture_output=1,text=1)
  if SK in src: print(r.stderr[-2500:])
  if r.returncode: raise SystemExit(src+'\n'+r.stderr[-3000:])
  return o
W=[]
for e in('c','cpp','S'): W+=[(f,1) for f in glob.glob(f'{C}/cores/esp32/**/*.{e}',recursive=True)+glob.glob(f'{C}/variants/esp32s3/*.{e}')]
lw=[]
for d in libs:
  rec=not('Adafruit' in d)
  for e in('c','cpp'): lw+=[(f,0) for f in glob.glob(d+('/**/*.' if rec else '/*.')+e,recursive=rec)]
lw=[x for x in lw if '/examples/' not in x[0]]
with T(3) as t:
  sk=list(t.map(cc,[(SK+'/main.cpp',0)])); co=list(t.map(cc,W)); lo=list(t.map(cc,lw))
ar=O+'/core.a'
if os.path.exists(ar):os.remove(ar)
S.run([X+'gcc-ar','cr',ar]+co,check=1)
lib=O+'/libs.a'
if os.path.exists(lib):os.remove(lib)
S.run([X+'gcc-ar','cr',lib]+lo,check=1)
r=S.run([X+'g++',f'-Wl,--Map={O}/h.map',f'-L{K}/lib',f'-L{K}/ld',f'-L{K}/qio_opi','-Wl,--wrap=esp_panic_handler','-Wl,--wrap=esp_bt_mem_release','-Wl,--wrap=esp_bt_controller_mem_release',f'@{K}/flags/ld_flags',f'@{K}/flags/ld_scripts','-Wl,--start-group']+sk+lo+[ar,f'@{K}/flags/ld_libs','-Wl,--end-group','-Wl,-EL','-o',O+'/h.elf'],capture_output=1,text=1)
if r.returncode: raise SystemExit(r.stderr[-3000:])
def et(*a): S.run(['python3','-m','esptool','--chip','esp32s3']+list(a),check=1,stdout=S.DEVNULL)
ff=['--flash-mode','dio','--flash-freq','80m','--flash-size','16MB']
et('elf2image',*ff,'-o',O+'/boot.bin',K+'/bin/bootloader_qio_80m.elf')
et('elf2image',*ff,'--elf-sha256-offset','0xb0','-o',O+'/app.bin',O+'/h.elf')
S.run(['python3',C+'/tools/gen_esp32part.py','-q',C+'/tools/partitions/app3M_fat9M_16MB.csv',O+'/part.bin'],check=1)
et('merge-bin','-o',O+'/full.bin','--flash-mode','keep','--flash-freq','keep','--flash-size','keep','0x0',O+'/boot.bin','0x8000',O+'/part.bin','0xe000',C+'/tools/partitions/boot_app0.bin','0x10000',O+'/app.bin')
S.run(f'{X}size -A {O}/h.elf | grep -E "dram0|flash|rtc"; ls -l {O}/*.bin; python3 -m esptool --chip esp32s3 image-info {O}/app.bin | tail -25',shell=1)
