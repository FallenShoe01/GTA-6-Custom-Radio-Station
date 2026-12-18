using System;
using System.IO;
using System.Threading;
using System.Text;

// Read settings only on commits from the native menu. Normal radio volume
// writes, song changes and manual in-app adjustments never trigger a reapply.
internal sealed class MenuEvents : IDisposable {
    private readonly string ini;
    private readonly EventWaitHandle level, restore;
    internal MenuEvents(int pid,string path) {
        ini=path;
        level=new EventWaitHandle(false,EventResetMode.AutoReset,@"Local\CustomRadio.Soloist.Level."+pid);
        restore=new EventWaitHandle(false,EventResetMode.AutoReset,@"Local\CustomRadio.Soloist.Restore."+pid);
    }
    internal Selection Read(ProfilePlan plan) {
        bool volume=level.WaitOne(0), preference=restore.WaitOne(0);
        if(!volume && !preference)return null;
        try{
            SoloistOptions opt=SoloistOptions.Read(File.ReadAllBytes(ini));
            return Commit(plan,opt,volume);
        }catch(Exception e){
            // A failed read never authorizes a volume write or a later restore.
            plan.Lost();
            ActivityLog.Write("Could not read Soloist settings. "+e.GetType().Name,true);
            return null;
        }
    }
    internal static Selection Commit(ProfilePlan plan,SoloistOptions opt,bool levelChanged) {
        Selection old=plan.Selected;
        bool apply=levelChanged && opt.Enabled && (old.Mode!=opt.Mode || old.Target!=opt.Target);
        if(!apply) {
            plan.Selected=new Selection(old.Mode,old.Target,opt.Restore);
            return null;
        }
        plan.Selected=new Selection(opt.Mode,opt.Target,opt.Restore);
        // Even when no player exists, consume the edit here. Never queue an
        // increase for a later login, resume, unmute or different device.
        plan.Lease.Done=true;
        if(opt.Mode==SoloistOptions.Unmanaged)plan.Lost();
        return plan.Selected;
    }
    internal void Close(){level.Dispose();restore.Dispose();}
    public void Dispose(){Close();}
    internal static void Check() {
        ProfilePlan plan=new ProfilePlan(new Selection(1,75,true));
        plan.Lease.Claim(91,75);
        SoloistOptions prefs=new SoloistOptions();
        prefs.Restore=false;
        SoloistOptions.Require(Commit(plan,prefs,false)==null && !plan.Selected.Restore && plan.Lease.Held);
        prefs.Target=60;
        SoloistOptions.Require(Commit(plan,prefs,false)==null && plan.Selected.Target==75);
        SoloistOptions.Require(Commit(plan,prefs,true).Target==60 && plan.Lease.Done);
        SoloistOptions.Require(Commit(plan,prefs,true)==null);
        prefs.Mode=0;
        SoloistOptions.Require(Commit(plan,prefs,true).Mode==0 && !plan.Lease.Held);
        prefs.Enabled=false;prefs.Mode=2;prefs.Target=98;
        SoloistOptions.Require(Commit(plan,prefs,true)==null && plan.Selected.Mode==0);
        string path=Path.GetTempFileName();
        try{
            int pid=System.Diagnostics.Process.GetCurrentProcess().Id;
            using(MenuEvents test=new MenuEvents(pid,path)){
                File.WriteAllText(path,"soloist_game_volume=62\nsoloist_volume_mode=limit\n");
                SoloistOptions.Require(test.Read(plan)==null);
                using(EventWaitHandle signal=EventWaitHandle.OpenExisting(@"Local\CustomRadio.Soloist.Level."+pid))signal.Set();
                SoloistOptions.Require(test.Read(plan).Target==62 && test.Read(plan)==null);
                File.WriteAllText(path,"soloist_restore_volume=0\n");
                using(EventWaitHandle signal=EventWaitHandle.OpenExisting(@"Local\CustomRadio.Soloist.Restore."+pid))signal.Set();
                SoloistOptions.Require(test.Read(plan)==null && !plan.Selected.Restore && plan.Selected.Target==62);
            }
        }finally{File.Delete(path);}
    }
}
