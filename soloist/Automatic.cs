using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Threading;

internal sealed class AutomaticMixer {
    internal readonly GameLifetime Game;
    internal readonly SoloistOptions Config;
    private readonly Mixer core=new Mixer();
    internal AutomaticMixer(GameLifetime game,SoloistOptions config){Game=game;Config=config;}
    private bool Running(){return !Game.WaitOne(0);}
    internal void Run(MenuEvents changes){
        try {
            using(LocalProfile app=new LocalProfile(core,new Selection(Config.Mode,Config.Target,Config.Restore),Running)){
                try {
                    ActivityLog.Write("Prepare early enabled. Mode "+SoloistOptions.Modes[Config.Mode]+", target "+Config.Target+"%.",true);
                    string Desktop;
                    while(Running()){
                        string note;
                        HashSet<uint> pids=SpotifastProcessLocator.Find(out note);
                        Selection ask=changes.Read(app.Plan);
                        if(!Running())break;
                        if(pids.Count==0){
                            app.Missing();core.Restore(); Desktop=note;
                            if(ask!=null)ActivityLog.Write("No verified local player. Live request dropped.",true);
                        }else{
                            Desktop=core.Update(pids,true);
                            if(core.ManualChange){
                                app.Plan.Lost();
                                ActivityLog.Write("Manual Windows volume change detected. Keeping it.",true);
                                break;
                            }
                            app.Step(pids,ask);
                        }
                        ActivityLog.Write(Desktop+"  |  Held "+core.Count+"  |  Reductions "+core.Changes);
                        if(Game.WaitOne(core.Count>0?400:250))break;
                    }
                } finally {
                    bool saved=core.HasSaved;
                    try {
                        Stopwatch grace=Stopwatch.StartNew();
                        app.ExitStatus(true);
                        if(core.NeedsPause(app.PausedPid,app.Busy) || (app.Busy && app.Plan.Lease.Held && app.Plan.Selected.Restore)){
                            ActivityLog.Write("Waiting up to 60 seconds for playback to pause before restoring.",true);
                            while(grace.ElapsedMilliseconds<60000 && (core.NeedsPause(app.PausedPid,app.Busy) ||
                                  (app.Busy && app.Plan.Lease.Held && app.Plan.Selected.Restore))){
                                Thread.Sleep(300);app.ExitStatus(false);
                            }
                        }
                        app.Finish();
                    }finally{
                        core.Restore(null,app.PausedPid,app.Busy);
                        if(saved || core.RestoreWarning)ActivityLog.Write(core.Latest,true);
                        if(core.RestoreWarning)ActivityLog.Write("A Windows level could not safely be restored. Check Volume mixer while paused.",true);
                        ActivityLog.Write("Stopped.",true);
                    }
                }
            }
        }catch(Exception problem){
            ActivityLog.Write("Stopped after "+problem.GetType().Name+". Check Windows app volume while paused.",true);
        }
    }
}
