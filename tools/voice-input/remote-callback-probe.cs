using System;
using System.Runtime.InteropServices;
using System.Threading;
class CallbackProbe {
 [DllImport("libdl.so.2")] static extern IntPtr dlopen(string file,int flags);
 [DllImport("libdl.so.2")] static extern IntPtr dlsym(IntPtr handle,string name);
 [DllImport("libdl.so.2")] static extern int dlclose(IntPtr handle);
 [DllImport("libglib-2.0.so.0")] static extern int g_main_context_iteration(IntPtr context,int mayBlock);
 [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void AudioCallback(IntPtr data,IntPtr user);
 [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Register(AudioCallback callback,IntPtr user);
 [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Unregister();
 [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int SizeOf();
 static AudioCallback keep;
 static int callbacks;
 static void OnData(IntPtr data,IntPtr user) {
  callbacks++;
  // Metadata only: inspect the verified eight-byte descriptor, never payload.
  if(data==IntPtr.Zero)return;
  int a=Marshal.ReadInt32(data,0),b=Marshal.ReadInt32(data,4);
  if(callbacks<=3)Console.WriteLine("DESCRIPTOR word0_small="+(a>=0&&a<=1048576? a.ToString():"pointer-or-other")+" word1_small="+(b>=0&&b<=1048576?b.ToString():"pointer-or-other"));
 }
 static int Main(string[] args) {
  if(args.Length!=1||args[0]!="--observe-descriptors"){Console.WriteLine("Explicit --observe-descriptors required. No audio samples are read or saved.");return 2;}
  IntPtr h=dlopen("/usr/lib/libcapi-network-bluetooth-tv.so.0.1.04_tv",2);
  if(h==IntPtr.Zero)return 3;
  Unregister off=null;bool registered=false;
  try {
   SizeOf size=(SizeOf)Marshal.GetDelegateForFunctionPointer(dlsym(h,"get_size_of_bt_hid_voice_data_s"),typeof(SizeOf));
   if(size()!=8){Console.WriteLine("Unsupported descriptor size");return 4;}
   Register on=(Register)Marshal.GetDelegateForFunctionPointer(dlsym(h,"bt_hid_set_audio_data_receive_cb"),typeof(Register));
   off=(Unregister)Marshal.GetDelegateForFunctionPointer(dlsym(h,"bt_hid_unset_audio_data_receive_cb"),typeof(Unregister));
   keep=new AudioCallback(OnData);
   int rc=on(keep,IntPtr.Zero);Console.WriteLine("REGISTER_RESULT="+rc);registered=rc==0;
   if(!registered)return 5;
   Console.WriteLine("DESCRIPTOR_OBSERVER_READY 45 seconds; press Mic normally. No remote-start command, no audio payload access, no upload.");
   DateTime deadline=DateTime.UtcNow.AddSeconds(45);
   while(DateTime.UtcNow<deadline){for(int i=0;i<32&&g_main_context_iteration(IntPtr.Zero,0)!=0;i++){} Thread.Sleep(10);}
   Console.WriteLine("CALLBACKS="+callbacks);return 0;
  } finally {if(registered&&off!=null)Console.WriteLine("UNREGISTER_RESULT="+off());GC.KeepAlive(keep);dlclose(h);}
 }
}
