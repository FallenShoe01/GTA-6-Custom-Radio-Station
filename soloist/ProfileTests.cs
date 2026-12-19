using System;
using System.IO;
using System.Text;
using System.Collections.Generic;

internal static class ProfileTests {
    private static void Assert(bool v,string name){
        if(!v)throw new InvalidOperationException("Failed check - "+name);
    }
    private static void Feed(PlayerState player,string message){
        using(MemoryStream stream=new MemoryStream(Encoding.UTF8.GetBytes(message)))
            player.Accept(PlayerEvent.Parse(stream));
    }
    private static PlayerState Source(int volume){
        PlayerState p=new PlayerState();
        Feed(p,"{\"type\":\"auth_state\",\"logged_in\":true,\"is_active\":true}");
        Feed(p,"{\"type\":\"playback_state\",\"is_active\":true,\"status\":\"playing\",\"volume\":"+volume+",\"item\":null}");
        return p;
    }
    private static ProfilePlan Auto(){
        return new ProfilePlan(new Selection(SoloistOptions.Limit,75,true));
    }
    private static ProfilePlan Claim(PlayerState p){
        ProfilePlan plan=Auto();
        int previous=p.Volume;
        Assert(plan.Choose(p,true,false,false)==75,"initial action");
        Feed(p,"{\"type\":\"volume_changed\",\"volume\":75}");
        plan.Confirm(p,previous,75,true);
        Assert(plan.Lease.Held,"verified change");
        return plan;
    }
    internal static void Check(){
        int port;
        Assert(PlayerEndpoint.Local("127.0.0.1","12345\r\n",out port) && port==12345,"local");
        Assert(!PlayerEndpoint.Local("0.0.0.0","1234",out port) &&
            !PlayerEndpoint.Local("localhost","1234",out port) &&
            !PlayerEndpoint.Local("127.0.0.1","65536",out port) &&
            !PlayerEndpoint.Local("127.0.0.1","0",out port),"endpoint rejection");
        PlayerState p=Source(97);
        ProfilePlan plan=Claim(p);
        Assert(plan.Choose(p,true,false,false)==-1 && plan.ForExit(p,true,false)==-1,"no repeat or live restore");
        Feed(p,"{\"type\":\"playback_changed\",\"status\":\"paused\"}");
        Assert(plan.ForExit(p,true,false)==97,"paused restore");
        Feed(p,"{\"type\":\"volume_changed\",\"volume\":41}");
        Feed(p,"{\"type\":\"volume_changed\",\"volume\":75}");
        Assert(plan.ForExit(p,true,false)==-1 && !plan.Lease.Held,"manual change away and back");
        p=Source(93);plan=Claim(p);
        Feed(p,"{\"type\":\"device_changed\",\"is_active\":false}");
        Assert(plan.ForExit(p,true,false)==-1 && !plan.Lease.Held,"handoff");
        p=Source(99);plan=Claim(p);
        plan.Lost();Assert(plan.Choose(p,true,false,false)==-1 && !plan.Lease.Held,"reconnect");
        p=Source(40);plan=Auto();
        Assert(plan.Choose(p,true,false,false)==-1,"low level kept");
        Feed(p,"{\"type\":\"volume_changed\",\"volume\":94}");
        Assert(plan.Choose(p,true,false,false)==-1,"manual increase kept");
        plan.Selected=new Selection(SoloistOptions.Fixed,45,true);
        Assert(plan.Choose(p,true,false,true)==45,"explicit change");
        p=Source(0);plan=Auto();
        Assert(plan.Choose(p,true,false,true)==-1,"in-app silence");
        p=Source(83);plan=Auto();
        Assert(plan.Choose(p,true,true,false)==-1 && plan.Choose(p,true,false,false)==-1,"Windows mute");
        p=Source(92);plan=Auto();
        Assert(plan.Choose(p,false,false,false)==-1 && plan.Choose(p,true,false,false)==75,"wait for preparation");
        plan.Confirm(p,92,75,false);
        Assert(!plan.Lease.Held && plan.Choose(p,true,false,false)==-1,"unconfirmed change");
        p=Source(95);plan=Claim(p);
        plan.Selected=new Selection(SoloistOptions.Unmanaged,70,true);
        Assert(plan.Choose(p,true,false,true)==-1 && !plan.Lease.Held,"unmanaged");
        p=Source(95);plan=Claim(p);
        Feed(p,"{\"type\":\"auth_state\",\"logged_in\":false,\"is_active\":false}");
        Assert(plan.ForExit(p,true,false)==-1 && !plan.Lease.Held,"logout");
    }

    // This optional report uses only local discovery and get_state. Never invoke
    // a volume write, request set_volume, output device names, or print media metadata.
    internal static void Report(){
        StringBuilder b=new StringBuilder("Soloist Native 1.5.0  /  Read-only check\r\n");
        b.AppendLine("No game files, Windows mixer levels or player settings changed.");
        try {
            string note;
            HashSet<uint> players=SpotifastProcessLocator.Find(out note);
            b.AppendLine(note);
            PlayerEndpoint endpoint=PlayerEndpoint.Find(players);
            if(endpoint==null)b.AppendLine("NO VERIFIED ENDPOINT. "+PlayerEndpoint.Diagnostic);
            else using(LocalPlayer link=new LocalPlayer(endpoint)){
                link.Open(players);link.Refresh();
                PlayerState s=link.State;
                b.AppendLine("Verified loopback endpoint owned by a Spotifast Soloist process.");
                b.AppendLine("Logged in = "+s.Logged+"   Active local device = "+s.Local);
                if(s.Local){
                    b.AppendLine("Soloist level = "+s.Volume+"%   Playback = "+(s.Quiet?"paused or idle":"busy"));
                    string audio;
                    bool prepared;
                    bool matching=Mixer.Inspect(players,endpoint.Pid,out audio,out prepared);
                    b.AppendLine(audio);
                    int planned=VolumePolicy.Target(1,s.Volume,75,true,true,matching,s.Muted,false);
                    b.AppendLine(planned<0?"Default limit would leave this level unchanged.":
                        "Default limit would lower this level to 75% if the Windows session is prepared and unmuted.");
                    b.AppendLine(!matching || s.Muted?"WAITING. Keep volume low. Check local Soloist, mute and session status.":"READY for a game test.");
                }
                else b.AppendLine("INACTIVE. No automatic in-app change would be made.");
            }
        }catch(Exception e){b.AppendLine("READ FAILED. "+e.GetType().Name+". No changes made.");}
        File.WriteAllText(Path.Combine(AppDomain.CurrentDomain.BaseDirectory,"Soloist-test.txt"),b.ToString());
    }
}
