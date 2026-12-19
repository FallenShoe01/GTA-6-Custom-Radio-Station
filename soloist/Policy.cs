// Shared by the worker, the read-only diagnostic and the decision table tests.
// -1 means no write. The two 0-100 values are Soloist percentages, never Windows levels.
internal static class VolumePolicy {
    internal static int Target(int mode,int now,int requested,bool verified,bool active,bool ready,bool muted,bool done) {
        if(done || !verified || !active || !ready || muted || now<=0 || now>100 || requested<0 || requested>100) return -1;
        if(mode!=1 && mode!=2) return -1;
        if(mode==1 && requested>=now) return -1;
        return requested==now ? -1 : requested;
    }
    internal static int Restore(int old,int applied,int now,bool enabled,bool same,bool active,bool quiet,bool muted,bool touched) {
        if(!enabled || !same || !active || !quiet || muted || touched) return -1;
        if(old<=0 || old>100 || applied<=0 || applied>100 || applied!=now || old==now) return -1;
        return old;
    }
    internal static bool CanRelease(bool sameLevel,bool inactive,bool verifiedPaused,bool muted,bool busy) {
        return sameLevel && !busy && (inactive || verifiedPaused || muted);
    }
}

// Explicit user requests can start a new one-shot action. A handoff, reconnect
// or manual change cancels ownership immediately, including on future exit.
internal sealed class VolumeLease {
    internal bool Done, Touched;
    internal int Original=-1, Applied=-1;
    internal bool Held {get{return !Touched && Original>0 && Applied>0;}}
    internal void GiveUp(){
        Original=Applied=-1; Done=true; Touched=true;
    }
    internal void Observe(int current,bool same){
        if(Held && (!same || current!=Applied))GiveUp();
    }
    internal void Claim(int previous,int value){
        if(!Held)Original=previous;
        Touched=false; Applied=value; Done=true;
        if(value==0 || value==Original)GiveUp();
    }
    internal static void Check(){
        for(int mode=0;mode<=2;mode++)
        for(int n=0;n<=100;n++)
        for(int v=0;v<=100;v++){
            int expected=mode==0 || n==0 || v==n || (mode==1 && v>n) ? -1 : v;
            SoloistOptions.Require(VolumePolicy.Target(mode,n,v,true,true,true,false,false)==expected);
            SoloistOptions.Require(VolumePolicy.Target(mode,n,v,true,true,true,true,false)==-1);
            SoloistOptions.Require(VolumePolicy.Target(mode,n,v,true,false,true,false,false)==-1);
            SoloistOptions.Require(VolumePolicy.Target(mode,n,v,true,true,true,false,true)==-1);
        }
        VolumeLease a=new VolumeLease();
        a.Claim(98,75);a.Observe(75,true);a.Claim(75,60);
        SoloistOptions.Require(a.Held && a.Original==98 && a.Applied==60);
        a.Observe(59,true);a.Observe(60,true);
        SoloistOptions.Require(a.Done && !a.Held && a.Touched);
        a.Claim(65,55);a.Observe(55,false);
        SoloistOptions.Require(!a.Held);
        a.Claim(65,0); SoloistOptions.Require(!a.Held);
        SoloistOptions.Require(VolumePolicy.Restore(95,75,75,true,true,true,true,false,false)==95);
        SoloistOptions.Require(VolumePolicy.Restore(95,75,75,true,true,true,false,false,false)==-1);
        SoloistOptions.Require(VolumePolicy.Restore(95,75,70,true,true,true,true,false,false)==-1);
        SoloistOptions.Require(!VolumePolicy.CanRelease(true,false,false,false,false));
        SoloistOptions.Require(!VolumePolicy.CanRelease(true,true,true,false,true));
        SoloistOptions.Require(VolumePolicy.CanRelease(true,true,false,false,false));
    }
}
