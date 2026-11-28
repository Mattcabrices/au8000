using System;
using System.Runtime.InteropServices;
class Probe {
 [DllImport("libdl.so.2")] static extern IntPtr dlopen(string file, int flags);
 [DllImport("libdl.so.2")] static extern IntPtr dlsym(IntPtr handle,string name);
 [DllImport("libdl.so.2")] static extern IntPtr dlerror();
 [DllImport("libdl.so.2")] static extern int dlclose(IntPtr handle);
 static int Main() {
  Console.WriteLine("METADATA ONLY: no callback registration, microphone activation, or audio capture");
  IntPtr h=dlopen("/usr/lib/libcapi-network-bluetooth-tv.so.0.1.04_tv",2);
  if(h==IntPtr.Zero){Console.WriteLine("LOAD_FAILED: "+Marshal.PtrToStringAnsi(dlerror()));return 1;}
  string[] names={"get_size_of_bt_hid_voice_data_s","bt_hid_set_audio_data_receive_cb","bt_hid_unset_audio_data_receive_cb","bt_hid_rc_start_sending_voice","bt_hid_rc_stop_sending_voice","bt_hid_set_smart_rc_voice_recognition_mode"};
  foreach(string name in names) Console.WriteLine(name+"="+(dlsym(h,name)!=IntPtr.Zero?"present":"missing"));
  dlclose(h);Console.WriteLine("METADATA_PROBE_COMPLETE");return 0;
 }
}
