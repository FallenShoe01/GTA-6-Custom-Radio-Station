// Only Soloist's documented local API, never a Spotify Connect "current device" command.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.WebSockets;
using System.Runtime.Serialization;
using System.Runtime.Serialization.Json;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

[DataContract]
internal sealed class PlayerEvent {
    [DataMember] public string type = null;
    [DataMember] public string command = null;
    [DataMember] public string status = null;
    [DataMember] public bool? logged_in = null;
    [DataMember] public bool? is_active = null;
    [DataMember] public int? volume = null;
    [DataMember] public bool? muted = null;
    [DataMember] public bool? is_muted = null;
    internal static PlayerEvent Parse(Stream stream){
        return (PlayerEvent)new DataContractJsonSerializer(typeof(PlayerEvent)).ReadObject(stream);
    }
}

internal sealed class PlayerState {
    internal bool Logged, Active, Snapshot, ExplicitMute;
    internal string Status="";
    internal int Volume=-1;
    internal long Epoch;
    internal bool Quiet { get { return Status=="paused" || Status=="idle"; } }
    internal bool Local { get {return Logged && Active && Snapshot && Volume>=0 && Volume<=100 &&
        (Quiet || Status=="playing" || Status=="buffering");} }
    internal bool Muted {get{return Volume<=0 || ExplicitMute;}}
    internal void Accept(PlayerEvent e){
        if(e==null || String.IsNullOrEmpty(e.type))throw new InvalidDataException();
        if(e.type=="error")throw new InvalidOperationException("Soloist rejected a query.");
        if(e.type=="auth_state"){
            Epoch++;
            Logged=e.logged_in==true;
            Active=e.is_active==true;
            Snapshot=false;Volume=-1;Status="";ExplicitMute=false;
        }
        if(e.type=="device_changed"){
            Epoch++;Active=e.is_active==true; Snapshot=false;
        }
        if(e.type=="playback_state"){
            if((e.is_active==true)!=Active)Epoch++;
            Active=e.is_active==true;
            Snapshot=true;
        }
        if(e.type=="playback_state" || e.type=="playback_changed")Status=e.status??"";
        if(e.type=="volume_changed" || e.type=="playback_state"){
            int v=e.volume??-1;
            if(v<0 || v>100)throw new InvalidDataException("Missing volume.");
            if(v!=Volume)Epoch++;
            Volume=v;
        }
        if(e.muted==true || e.is_muted==true){Epoch++;ExplicitMute=true;}
        else if(e.muted==false || e.is_muted==false)ExplicitMute=false;
    }
}

internal sealed class LocalPlayer : IDisposable {
    private readonly ClientWebSocket ws=new ClientWebSocket();
    private readonly byte[] buffer=new byte[8192];
    private readonly MemoryStream incoming=new MemoryStream();
    private Task<WebSocketReceiveResult> pending;
    internal readonly PlayerEndpoint Endpoint;
    internal readonly PlayerState State=new PlayerState();
    internal LocalPlayer(PlayerEndpoint endpoint){Endpoint=endpoint;}
    private static void Wait(Task task){
        if(!task.Wait(1800))throw new TimeoutException();
        task.GetAwaiter().GetResult();
    }
    internal void Open(HashSet<uint> pids){
        if(!Endpoint.Matches(pids))throw new InvalidOperationException();
        ws.Options.Proxy=new WebProxy();
        Wait(ws.ConnectAsync(new Uri("ws://127.0.0.1:"+Endpoint.Port.ToString(System.Globalization.CultureInfo.InvariantCulture)+"/"),CancellationToken.None));
        if(!Endpoint.Matches(pids))throw new InvalidOperationException();
        Expect("auth_state");
        if(State.Logged)Expect("playback_state");
    }
    private void Send(string json){
        Wait(ws.SendAsync(new ArraySegment<byte>(Encoding.UTF8.GetBytes(json)),WebSocketMessageType.Text,true,CancellationToken.None));
    }
    private PlayerEvent Next(int wait){
        if(pending==null)pending=ws.ReceiveAsync(new ArraySegment<byte>(buffer),CancellationToken.None);
        if(!pending.Wait(wait))return null;
        WebSocketReceiveResult r=pending.GetAwaiter().GetResult(); pending=null;
        if(r.MessageType!=WebSocketMessageType.Text || incoming.Length+r.Count>262144)throw new InvalidDataException();
        incoming.Write(buffer,0,r.Count);
        if(!r.EndOfMessage)return null;
        incoming.Position=0;
        PlayerEvent e;
        using(MemoryStream message=new MemoryStream(incoming.ToArray()))e=PlayerEvent.Parse(message);
        incoming.SetLength(0);
        State.Accept(e);
        return e;
    }
    private void Expect(string type){
        Stopwatch time=Stopwatch.StartNew();
        while(time.ElapsedMilliseconds<1500){
            PlayerEvent e=Next(80);
            if(e!=null && e.type==type)return;
        }
        throw new TimeoutException();
    }
    internal void Drain(){
        // Keep exactly one pending asynchronous read. Never accumulate an event queue.
        for(int i=0;i<64;i++){
            PlayerEvent e=Next(0);
            if(e==null && pending!=null)return;
        }
        throw new InvalidDataException("Event backlog.");
    }
    internal void Refresh(){
        Drain();
        if(!State.Logged)return;
        Send("{\"type\":\"command\",\"command\":\"get_state\"}");
        Expect("playback_state");
        Drain();
    }
    internal bool SetChecked(int target,int expected,long expectedEpoch,HashSet<uint> pids,bool requireQuiet,Func<bool> allowed){
        if(target<0 || target>100 || !Endpoint.Matches(pids))return false;
        Refresh();
        if(!allowed())return false;
        Drain();
        if(!State.Local || State.Muted || State.Volume!=expected || State.Epoch!=expectedEpoch || (requireQuiet && !State.Quiet))return false;
        Send("{\"type\":\"command\",\"command\":\"set_volume\",\"volume\":"+target.ToString(System.Globalization.CultureInfo.InvariantCulture)+"}");
        Stopwatch time=Stopwatch.StartNew();
        while(time.ElapsedMilliseconds<1700){
            PlayerEvent e=Next(100);
            if(!State.Local || State.Epoch>expectedEpoch+1 || (State.Volume!=expected && State.Volume!=target))return false;
            if(e!=null && e.type=="command_result" && e.command=="set_volume")break;
        }
        // Dispatch is asynchronous. A command acknowledgement alone is not proof.
        for(int i=0;i<3;i++){
            Refresh();
            if(!State.Local || State.Epoch>expectedEpoch+1)return false;
            if(State.Volume==target)return true;
            if(State.Volume!=expected)return false;
            Thread.Sleep(90);
        }
        return false;
    }
    public void Dispose(){
        try {ws.Abort();}catch{}
        ws.Dispose();incoming.Dispose();
        if(pending!=null)pending.ContinueWith(delegate(Task<WebSocketReceiveResult> t){GC.KeepAlive(t.Exception);},TaskContinuationOptions.OnlyOnFaulted);
    }
}
