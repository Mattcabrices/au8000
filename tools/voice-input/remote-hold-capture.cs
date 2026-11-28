using System;
using System.IO;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Threading;
class HoldCapture {
 [DllImport("libdl.so.2")] static extern IntPtr dlopen(string file,int flags);
 [DllImport("libdl.so.2")] static extern IntPtr dlsym(IntPtr h,string name);
 [DllImport("libdl.so.2")] static extern int dlclose(IntPtr h);
 [DllImport("libglib-2.0.so.0")] static extern int g_main_context_iteration(IntPtr c,int block);
 [DllImport("libc.so.6",SetLastError=true)] static extern int open(string file,int flags);
 [DllImport("libc.so.6",SetLastError=true)] static extern int read(int fd,byte[] buf,UIntPtr count);
 [DllImport("libc.so.6")] static extern int close(int fd);
 [DllImport("libc.so.6")] static extern int access(string path,int mode);
 [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void AudioCallback(IntPtr data,IntPtr user);
 [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Register(AudioCallback callback,IntPtr user);
 [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int NoArgs();
 [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int StartStop(IntPtr address);
 static readonly object sync=new object();static MemoryStream pcm=new MemoryStream();
 static AudioCallback keep;static bool recording,overflow;static volatile bool stopping;static int chunks;
 static void OnAudio(IntPtr data,IntPtr user) {
  lock(sync){
   if(!recording||data==IntPtr.Zero)return;
   int n=Marshal.ReadInt32(data,0);IntPtr ptr=Marshal.ReadIntPtr(data,4);
   if(n<=0||n>16384||(n&1)!=0||ptr==IntPtr.Zero||pcm.Length+n>384000){overflow=true;recording=false;return;}
   byte[] bytes=new byte[n];Marshal.Copy(ptr,bytes,0,n);pcm.Write(bytes,0,n);chunks++;
  }
 }
 static void WriteWav(string path,byte[] bytes,int rate) {
  using(BinaryWriter w=new BinaryWriter(new FileStream(path,FileMode.CreateNew,FileAccess.Write,FileShare.None))){
   w.Write(System.Text.Encoding.ASCII.GetBytes("RIFF"));w.Write(36+bytes.Length);w.Write(System.Text.Encoding.ASCII.GetBytes("WAVEfmt "));
   w.Write(16);w.Write((short)1);w.Write((short)1);w.Write(rate);w.Write(rate*2);w.Write((short)2);w.Write((short)16);
   w.Write(System.Text.Encoding.ASCII.GetBytes("data"));w.Write(bytes.Length);w.Write(bytes);
  }
 }
 static int Listen() {
  const string dir="/opt/usr/local/au8000/voice/0.2";
  const string socket="/tmp/au8000-deepseek-0/control";
  int serial=0;
  // Keep Samsung's library loaded while its GLib sources may still exist.
  // Individual attempts take/drop an extra reference without unloading it.
  IntPtr resident=dlopen("/usr/lib/libcapi-network-bluetooth-tv.so.0.1.04_tv",2);
  if(resident==IntPtr.Zero)return 3;
  keep=new AudioCallback(OnAudio);
  Console.CancelKeyPress+=delegate(object sender,ConsoleCancelEventArgs e){e.Cancel=true;stopping=true;};
  Console.WriteLine("VOICE READY: hold Mic, speak, release to send to DeepSeek. Back cancels capture. Bixby shortcut is handled by our UI.");
  while(!stopping&&access(socket,0)==0){
   string wav="/tmp/au8000-voice-live-"+Process.GetCurrentProcess().Id+"-"+(++serial)+".wav";
   int rc=9;
   try {
    rc=Capture(new string[]{"--capture-one-hold-native",wav},true);
    if(rc==0&&!stopping&&access(socket,0)==0){
     Console.WriteLine("VOICE: transcribing and sending...");
     ProcessStartInfo info=new ProcessStartInfo("/usr/bin/dotnet",
      dir+"/elf-run.dll "+dir+"/voice-input run --provider deepseek --wav "+wav+
      " --key-file /opt/usr/local/au8000/config/deepseek/api-key --socket "+socket+" --send --deadline 45");
     info.UseShellExecute=false;
     using(Process child=Process.Start(info)){
      Stopwatch deadline=Stopwatch.StartNew();
      while(!child.WaitForExit(100)){
       if(stopping||access(socket,0)!=0||deadline.ElapsedMilliseconds>55000){
        var kill=typeof(Process).GetMethod("Kill",new Type[]{typeof(bool)});
        if(kill!=null)kill.Invoke(child,new object[]{true});else child.Kill();
        child.WaitForExit();break;
       }
      }
      Console.WriteLine(child.ExitCode==0?"VOICE SENT":"VOICE FAILED (not retried)");
     }
    } else if(rc!=9&&rc!=7) {Console.WriteLine("VOICE capture failed: "+rc);Thread.Sleep(500);}
   } catch(Exception e) {Console.WriteLine("VOICE error: "+e.GetType().Name);Thread.Sleep(1000);}
   finally {if(File.Exists(wav))File.Delete(wav);}
  }
  Console.WriteLine("VOICE STOPPED: CLI closed");return 0;
 }
 static bool WaitForHoldEvent(long elapsed,long pressed) { return pressed>=0||elapsed<45000; }
 static bool HoldExpired(long elapsed,long pressed) { return pressed>=0&&elapsed-pressed>10000; }
 static int Main(string[] args) {
  if(args.Length==1&&args[0]=="--selftest-timing") {
   bool ok=WaitForHoldEvent(44999,-1)&&!WaitForHoldEvent(45000,-1)
    &&WaitForHoldEvent(45001,44999)&&WaitForHoldEvent(54999,44999)
    &&!HoldExpired(54999,44999)&&HoldExpired(55000,44999);
   Console.WriteLine(ok?"HOLD_TIMING_SELFTEST_OK checks=6":"HOLD_TIMING_SELFTEST_FAILED");return ok?0:1;
  }
  if(args.Length==1&&args[0]=="--listen")return Listen();
  if(args.Length==1&&args[0]=="--stop-voice") {
   IntPtr h=dlopen("/usr/lib/libcapi-network-bluetooth-tv.so.0.1.04_tv",2);if(h==IntPtr.Zero)return 3;
   try {StartStop stopControl=(StartStop)Marshal.GetDelegateForFunctionPointer(dlsym(h,"bt_hid_rc_stop_sending_voice"),typeof(StartStop));Console.WriteLine("STOP_VOICE_RESULT="+stopControl(IntPtr.Zero));return 0;} finally {dlclose(h);}
  }
  if(args.Length==2&&args[0]=="--selftest-wav") {WriteWav(args[1],new byte[3200],16000);Console.WriteLine("WAV_SELFTEST_OK");return 0;}
  return Capture(args,false);
 }
 static int Capture(string[] args,bool quietIdle) {
  if(args.Length!=2||(args[0]!="--capture-one-hold"&&args[0]!="--capture-one-hold-native")||IntPtr.Size!=4){Console.WriteLine("Usage: --capture-one-hold NEW_WAV_PATH. Records only while remote Mic is physically held. No upload.");return 2;}
  lock(sync){recording=false;overflow=false;chunks=0;pcm=new MemoryStream();}
  if(File.Exists(args[1])){Console.WriteLine("Output already exists");return 2;}
  IntPtr lib=dlopen("/usr/lib/libcapi-network-bluetooth-tv.so.0.1.04_tv",2);if(lib==IntPtr.Zero)return 3;
  int fd=-1;NoArgs off=null;StartStop start=null,stop=null;bool registered=false,streamStarted=false;bool native=args[0]=="--capture-one-hold-native";
  try {
   NoArgs size=(NoArgs)Marshal.GetDelegateForFunctionPointer(dlsym(lib,"get_size_of_bt_hid_voice_data_s"),typeof(NoArgs));if(size()!=8)return 4;
   Register on=(Register)Marshal.GetDelegateForFunctionPointer(dlsym(lib,"bt_hid_set_audio_data_receive_cb"),typeof(Register));
   off=(NoArgs)Marshal.GetDelegateForFunctionPointer(dlsym(lib,"bt_hid_unset_audio_data_receive_cb"),typeof(NoArgs));
   fd=open("/dev/input/event5",0x80800);if(fd<0){Console.WriteLine("Cannot open captured remote input");return 5;}
   if(native){
    start=(StartStop)Marshal.GetDelegateForFunctionPointer(dlsym(lib,"bt_hid_rc_start_sending_voice"),typeof(StartStop));
    stop=(StartStop)Marshal.GetDelegateForFunctionPointer(dlsym(lib,"bt_hid_rc_stop_sending_voice"),typeof(StartStop));
   }
   if(keep==null)keep=new AudioCallback(OnAudio);int rc=on(keep,IntPtr.Zero);if(!quietIdle||rc!=0)Console.WriteLine("REGISTER_RESULT="+rc);registered=rc==0;if(!registered)return 6;
   if(!quietIdle)Console.WriteLine("HOLD_CAPTURE_READY: hold Mic and speak; release ends the single local recording. Native mode controls remote audio only while held. No upload.");
   Stopwatch clock=Stopwatch.StartNew();long pressed=-1,released=-1;byte[] ev=new byte[16];int used=0;
   while(WaitForHoldEvent(clock.ElapsedMilliseconds,pressed)){
    if(stopping||access("/tmp/au8000-deepseek-0/control",0)!=0){Console.WriteLine("CLI closed; capture disarmed");return 9;}
    for(int i=0;i<32&&g_main_context_iteration(IntPtr.Zero,0)!=0;i++){}
    byte[] buf=new byte[16-used];int n=read(fd,buf,(UIntPtr)buf.Length);
    if(n>0){Buffer.BlockCopy(buf,0,ev,used,n);used+=n;
     if(used==16){used=0;int type=BitConverter.ToUInt16(ev,8),code=BitConverter.ToUInt16(ev,10),value=BitConverter.ToInt32(ev,12);
      if(type==1&&code==216&&value==1&&pressed<0){pressed=clock.ElapsedMilliseconds;lock(sync){recording=true;}Console.WriteLine("MIC_RECORDING_ON IDLE_MS="+pressed);if(native){int sr=start(IntPtr.Zero);Console.WriteLine("START_VOICE_RESULT="+sr);streamStarted=sr==0||sr==-115;if(!streamStarted)return 11;}}
      if(type==1&&code==216&&value==0&&pressed>=0){lock(sync){recording=false;}released=clock.ElapsedMilliseconds;Console.WriteLine("MIC_RECORDING_OFF");if(streamStarted){Console.WriteLine("STOP_VOICE_RESULT="+stop(IntPtr.Zero));streamStarted=false;}break;}
      if(type==1&&(code==1||code==158||code==174||code==102)&&value==1){lock(sync){recording=false;}Console.WriteLine("CAPTURE_CANCELLED");return 7;}
     }
    }
    if(pressed>=0&&(HoldExpired(clock.ElapsedMilliseconds,pressed)||overflow)){lock(sync){recording=false;}Console.WriteLine("CAPTURE_LIMIT_NO_UPLOAD");return 8;}
    Thread.Sleep(5);
   }
   lock(sync){recording=false;}
   if(released<0||pcm.Length<3200){if(!quietIdle||pressed>=0)Console.WriteLine("No complete usable hold: released="+(released>=0)+" bytes="+pcm.Length+" chunks="+chunks+" elapsed_ms="+clock.ElapsedMilliseconds);return 9;}
   byte[] audio=pcm.ToArray();long hold=released-pressed;double inferred=audio.Length/2.0/(hold/1000.0);
   Console.WriteLine("PCM_BYTES="+audio.Length+" CHUNKS="+chunks+" HOLD_MS="+hold+" ESTIMATED_MONO_S16_RATE="+inferred.ToString("F1",System.Globalization.CultureInfo.InvariantCulture));
   if(inferred<12000||inferred>19000){Array.Clear(audio,0,audio.Length);Console.WriteLine("Unverified sample rate; no WAV saved");return 10;}
   // Rate is provisional until the fixed-phrase transcription test succeeds.
   WriteWav(args[1],audio,16000);Array.Clear(audio,0,audio.Length);Console.WriteLine("LOCAL_WAV_SAVED provisional s16le mono 16000Hz; no upload");return 0;
  } finally {lock(sync){recording=false;}if(streamStarted&&stop!=null)Console.WriteLine("STOP_VOICE_RESULT="+stop(IntPtr.Zero));if(registered&&off!=null){int ur=off();if(!quietIdle||ur!=0)Console.WriteLine("UNREGISTER_RESULT="+ur);}if(fd>=0)close(fd);GC.KeepAlive(keep);dlclose(lib);pcm.Dispose();}
 }
}
