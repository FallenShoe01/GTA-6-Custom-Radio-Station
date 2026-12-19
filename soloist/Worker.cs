// Custom Radio Soloist Native 1.5.0. .NET Framework 4.x, x64, no UI.
using System;
using System.IO;
using System.Diagnostics;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;

internal static class ActivityLog {
    private static string output;
    private static string previous;
    private static int lines;
    internal static void Start(string path) {
        output=path;
        try { File.WriteAllText(path,"Custom Radio Soloist Native 1.5.0    "+DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss")+Environment.NewLine); }
        catch { output=null; }
    }
    internal static void Write(string text,bool important=false) {
        lock(typeof(ActivityLog)){
        if(output==null || (!important && (previous==text || lines>=180))) return;
        previous=text; lines++;
        try {File.AppendAllText(output,DateTime.Now.ToString("HH:mm:ss")+"  "+text+Environment.NewLine);}
        catch { } } // Logging is optional. Never skip restoration for a log error.
    }
}

// One wait-only handle identifies this launch even if the PID is later reused.
internal sealed class GameLifetime : System.Threading.WaitHandle {
    [DllImport("kernel32.dll",SetLastError=true)]
    private static extern SafeWaitHandle OpenProcess(uint access,bool inherit,int pid);
    internal int Pid;
    private GameLifetime() { }
    internal static void CheckWait(){
        using(Process self=Process.GetCurrentProcess())
        using(GameLifetime sample=new GameLifetime()) {
            sample.SafeWaitHandle=OpenProcess(0x00100000u,false,self.Id);
            SoloistOptions.Require(!sample.SafeWaitHandle.IsInvalid && !sample.WaitOne(0));
            SoloistOptions.Require(SpotifastProcessLocator.DirectParent(self.Id)>0);
        }
    }
    internal static GameLifetime FromParent() {
        using(Process self=Process.GetCurrentProcess()){
            int parent=SpotifastProcessLocator.DirectParent(self.Id);
            if(parent<=0) return null;
            SafeWaitHandle handle=OpenProcess(0x00100000u,false,parent); // SYNCHRONIZE only
            try {
                if(handle==null || handle.IsInvalid) return null;
                using(Process game=Process.GetProcessById(parent)){
                    if(!String.Equals(game.ProcessName,"vodka",StringComparison.OrdinalIgnoreCase) ||
                       game.SessionId!=self.SessionId || game.StartTime.ToUniversalTime()>self.StartTime.ToUniversalTime())
                        return null;
                }
                GameLifetime result=new GameLifetime();
                result.Pid=parent;
                result.SafeWaitHandle=handle;
                handle=null;
                return result;
            } finally { if(handle!=null) handle.Dispose(); }
        }
    }
}

internal static class Worker {
    internal static void Tests(){
        SoloistOptions.Check();
        VolumeLease.Check();
        MenuEvents.Check();
        ProfileTests.Check();
        GameLifetime.CheckWait();
        SpotifastProcessLocator.Candidates c=new SpotifastProcessLocator.Candidates();
        c.Add(10,0,"Spotifast.exe"); c.Add(20,10,"soloist.exe"); c.Add(21,10,"SOLOIST.EXE");
        c.Add(22,20,"soloist.exe"); c.Add(23,999,"soloist.exe"); c.Add(24,24,"soloist.exe");
        SoloistOptions.Require(c.Root(20)==10 && c.Root(21)==10 && c.Root(22)==10 && c.Root(23)==0 && c.Root(24)==0);
        HashSet<uint> p=new HashSet<uint>{20u,21u,22u};
        SoloistOptions.Require(Mixer.Quiet==0.01f && Mixer.CanLower(1f,0) && !Mixer.CanLower(.001f,0) && !Mixer.CanLower(.5f,1));
        SoloistOptions.Require(Mixer.Eligible(p,20,0,0,0,true) && Mixer.Eligible(p,21,0,0,1,true));
        SoloistOptions.Require(!Mixer.Eligible(p,22,0,0,2,true) && !Mixer.Eligible(p,24,0,0,1,true) && !Mixer.Eligible(p,20,1,0,1,true));
    }
    [MTAThread]
    private static int Main(string[] args){
        try {
            if(args.Length==1 && args[0]=="--self-test"){
                try { Tests();return 0; }
                catch(Exception problem){
                    File.WriteAllText(Path.Combine(AppDomain.CurrentDomain.BaseDirectory,"SelfTestFailed.txt"),problem.ToString());
                    return 2;
                }
            }
            if(args.Length==1 && args[0]=="--probe"){
                ProfileTests.Report();return 0;
            }
            using(GameLifetime game=GameLifetime.FromParent()){
                if(game==null || game.WaitOne(0))return 0;
                string dir=AppDomain.CurrentDomain.BaseDirectory;
                string ini=Path.Combine(dir,"radio.ini");
                ActivityLog.Start(Path.Combine(dir,"soloist-mixer.log"));
                byte[] data=null;
                for(int n=0;n<10;n++){
                    try { data=File.ReadAllBytes(ini); if(data.Length>0)break; }
                    catch(IOException) { if(n==9)throw; }
                    if(game.WaitOne(100))return 0;
                }
                SoloistOptions config=SoloistOptions.Read(data);
                if(!config.Enabled){ActivityLog.Write("Disabled in radio.ini. No mixer activity.");return 0;}
                bool created;
                using(System.Threading.Mutex only=new System.Threading.Mutex(false,SoloistOptions.MutexName,out created)){
                    if(!created){
                        ActivityLog.Write("Another Soloist Mixer instance is open. Close it before starting the game.");
                        return 0;
                    }
                    using(MenuEvents changes=new MenuEvents(game.Pid,ini))
                        new AutomaticMixer(game,config).Run(changes);
                }
            }
            return 0;
        }catch(Exception e){
            ActivityLog.Write("Stopped. "+e.GetType().Name+"  "+e.Message,true);
            return 1;
        }
    }
}
