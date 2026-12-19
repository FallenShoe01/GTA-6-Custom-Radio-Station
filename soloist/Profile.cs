using System;
using System.Collections.Generic;
using System.Diagnostics;

internal sealed class Selection {
    internal readonly int Mode,Target;
    internal readonly bool Restore;
    internal Selection(int mode,int target,bool restore){
        Mode=mode;Target=target;Restore=restore;
    }
}

internal sealed class ProfilePlan {
    internal readonly VolumeLease Lease=new VolumeLease();
    internal Selection Selected;
    internal long Stamp=-1;
    internal string Note="Waiting for a verified local player.";
    internal ProfilePlan(Selection initial){Selected=initial;}
    internal void Lost(){
        if(Lease.Held)Note="Player changed or disconnected. Restore canceled.";
        Lease.GiveUp();
    }
    internal void Observe(PlayerState s,bool muted) {
        if(Lease.Held && (s.Epoch!=Stamp || !s.Local || s.Muted || muted || s.Volume!=Lease.Applied)){
            Note="A manual change, mute or device switch ended automatic control.";
            Lease.GiveUp();
        }
    }
    internal int Choose(PlayerState s,bool ready,bool muted,bool explicitRequest){
        Observe(s,muted);
        if(Selected.Mode==SoloistOptions.Unmanaged){
            Lease.GiveUp();Note="Unmanaged. In-app volume left alone.";return -1;
        }
        if(Lease.Done && !explicitRequest)return -1;
        if(!s.Local){
            Note="Soloist is not the active local player. No change.";
            Lease.GiveUp();return -1;
        }
        if(s.Muted || muted){
            Note="Muted or at zero. No change this run.";
            Lease.GiveUp();return -1;
        }
        if(!ready){
            Note=explicitRequest?"No prepared session. Adjust the target again when ready.":"Waiting for a prepared Windows audio session.";return -1;
        }
        int target=VolumePolicy.Target(Selected.Mode,s.Volume,Selected.Target,true,s.Local,ready,s.Muted||muted,false);
        Lease.Done=true;
        if(target<0)Note="Kept the current in-app level of "+s.Volume+"%.";
        return target;
    }
    internal void Confirm(PlayerState s,int previous,int target,bool confirmed){
        if(!confirmed || !s.Local || s.Volume!=target){
            Note="Change unconfirmed. No repeat or automatic restore.";
            Lease.GiveUp();return;
        }
        Lease.Claim(previous,target); Stamp=s.Epoch;
        Note=target==0?"Silenced. Raise the volume yourself to resume.":
            "Applied once, from "+previous+"% to "+target+"%.";
    }
    internal int ForExit(PlayerState s,bool ready,bool muted){
        Observe(s,muted);
        return VolumePolicy.Restore(Lease.Original,Lease.Applied,s.Volume,Selected.Restore,
            ready && Lease.Held && s.Epoch==Stamp,s.Local,s.Quiet,s.Muted || muted,Lease.Touched);
    }
}

internal sealed class LocalProfile : IDisposable {
    internal readonly ProfilePlan Plan;
    private readonly Mixer core;
    private readonly Func<bool> running;
    private LocalPlayer link;
    private long retry, refresh;
    private readonly Stopwatch clock=Stopwatch.StartNew();
    internal bool Busy;
    internal uint PausedPid;
    internal volatile string Display="Waiting for Soloist.";
    private string logged;
    internal LocalProfile(Mixer mixer,Selection defaults,Func<bool> live){
        core=mixer;Plan=new ProfilePlan(defaults);running=live;
    }
    private void LogStatus(){
        if(logged!=Plan.Note) {ActivityLog.Write(Plan.Note);logged=Plan.Note;}
        Display=Plan.Note+((link!=null && link.State.Local)?"   Local "+link.State.Volume+"%":"");
    }
    private void Drop(){
        if(link!=null){link.Dispose();link=null;}
        retry=clock.ElapsedMilliseconds+3000;
        PausedPid=0;Busy=false;
    }
    private void Failure(Exception e){
        if(Plan.Lease.Held)Plan.Lost();
        else if(!Plan.Lease.Done)Plan.Note="Local control unavailable. "+e.GetType().Name+". Windows mixer remains active.";
        Drop(); LogStatus();
    }
    internal void Missing(){
        if(link!=null || Plan.Lease.Held)Plan.Lost();
        if(link!=null)Drop();
        LogStatus();
    }
    private bool ReadyNow(bool exiting){
        if(link==null || (!exiting && !running()))return false;
        string note;
        HashSet<uint> fresh=SpotifastProcessLocator.Find(out note);
        bool prepared;
        return link.Endpoint.Matches(fresh) && core.Recheck(link.Endpoint.Pid) &&
            Mixer.Inspect(fresh,link.Endpoint.Pid,out note,out prepared) && prepared && (exiting || running());
    }
    internal void Step(HashSet<uint> pids,Selection request){
        bool user=request!=null;
        if(user){
            Plan.Selected=request;
            // A native edit is never queued for a future device or session.
            Plan.Lease.Done=true;
        }
        try {
            if(Plan.Selected.Mode==SoloistOptions.Unmanaged){
                Plan.Lost();Plan.Note="Unmanaged. In-app volume left alone.";
                if(link!=null)Drop();return;
            }
            if(link!=null && !pids.Contains(link.Endpoint.Pid)){
                Plan.Lost();Drop();return;
            }
            if(link==null){
                if(Plan.Lease.Done && !user)return;
                if(!user && clock.ElapsedMilliseconds<retry)return;
                retry=clock.ElapsedMilliseconds+3000;
                PlayerEndpoint endpoint=PlayerEndpoint.Find(pids);
                if(endpoint==null){
                    Plan.Note="No verified local Soloist endpoint. Windows mixer only.";return;
                }
                link=new LocalPlayer(endpoint);link.Open(pids);
            }
            link.Drain();
            if(user || clock.ElapsedMilliseconds>=refresh){
                link.Refresh();refresh=clock.ElapsedMilliseconds+4000;
            }
            PlayerState s=link.State;
            if(!s.Logged){Plan.Lost();Plan.Note="Soloist is signed out. No volume change.";return;}
            if(!Plan.Lease.Done && !user && Plan.Stamp>=0 && s.Epoch!=Plan.Stamp){
                Plan.Lost();Plan.Note="Player state changed during preparation. Automatic volume skipped.";return;
            }
            if(!Plan.Lease.Done && !user && !s.Local){
                Plan.Lost();Plan.Note="Local player inactive. Automatic volume skipped.";return;
            }
            if(!Plan.Lease.Done && !user)Plan.Stamp=s.Epoch;
            bool ready=core.IsPrepared(link.Endpoint.Pid);
            int target=Plan.Choose(s,ready,core.SawMuted,user);
            if(target<0)return;
            int before=s.Volume;
            Plan.Note="Volume request could not be verified. No retry.";
            bool ok=link.SetChecked(target,before,s.Epoch,pids,false,delegate{return ReadyNow(false);});
            Plan.Confirm(s,before,target,ok);
        }catch(Exception e){Failure(e);}
        finally { LogStatus(); }
    }
    internal void ExitStatus(bool finalCheck){
        Busy=false;PausedPid=0;
        if(link==null)return;
        try{
            if(finalCheck || clock.ElapsedMilliseconds>=refresh){
                link.Refresh();refresh=clock.ElapsedMilliseconds+1500;
            } else link.Drain();
            PlayerState s=link.State;
            Plan.Observe(s,core.SawMuted);
            if(!s.Local)return;
            Busy=!s.Quiet;
            if(s.Quiet)PausedPid=link.Endpoint.Pid;
        }catch(Exception e){Failure(e);}
    }
    internal void Finish(){
        try {
            ExitStatus(true);
            if(link==null || !Plan.Lease.Held)return;
            PlayerState s=link.State;
            int v=Plan.ForExit(s,core.IsPrepared(link.Endpoint.Pid),core.SawMuted);
            if(v<0){ActivityLog.Write("Skipped in-app restoration by setting, activity or changed state.",true);return;}
            string note;
            HashSet<uint> pids=SpotifastProcessLocator.Find(out note);
            bool ok=link.SetChecked(v,s.Volume,s.Epoch,pids,true,delegate{return ReadyNow(true);});
            ActivityLog.Write(ok?"Restored Soloist in-app volume to "+v+"%.":"In-app restore skipped or unconfirmed.",true);
            ExitStatus(true);
        }catch(Exception e){Failure(e);}
    }
    public void Dispose(){ Drop(); }
}
