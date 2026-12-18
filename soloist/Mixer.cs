// Core from the tested Soloist Mixer 1.2.0. Added local identity and guarded restoration checks.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;

internal static class SpotifastProcessLocator {
    // Windows process snapshot exposes names and parent IDs without looking at
    // process command lines, credentials, connection tokens or player settings.
    [StructLayout(LayoutKind.Sequential,CharSet=CharSet.Unicode)]
    private struct Entry {
        public uint size,uses,pid;
        public UIntPtr heap;
        public uint module,threads,parent;
        public int priority;
        public uint flags;
        [MarshalAs(UnmanagedType.ByValTStr,SizeConst=260)] public string name;
    }
    [DllImport("kernel32.dll",SetLastError=true)] static extern IntPtr CreateToolhelp32Snapshot(uint flags,uint pid);
    [DllImport("kernel32.dll",ExactSpelling=true,CharSet=CharSet.Unicode)] static extern bool Process32FirstW(IntPtr snapshot,ref Entry entry);
    [DllImport("kernel32.dll",ExactSpelling=true,CharSet=CharSet.Unicode)] static extern bool Process32NextW(IntPtr snapshot,ref Entry entry);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    // Resolve a chain of Soloist processes to one Spotifast. Names and
    // parent IDs are read from the same snapshot. Skip other applications.
    internal sealed class Candidates {
        internal readonly Dictionary<uint,uint> parent = new Dictionary<uint,uint>();
        internal readonly HashSet<uint> apps = new HashSet<uint>();
        internal void Add(uint pid, uint ppid, string name) {
            if (String.Equals(name,"spotifast.exe",StringComparison.OrdinalIgnoreCase)) apps.Add(pid);
            if (String.Equals(name,"soloist.exe",StringComparison.OrdinalIgnoreCase)) parent[pid]=ppid;
        }
        internal uint Root(uint pid) {
            if (pid==0 || !parent.ContainsKey(pid)) return 0;
            uint node=pid;
            for (int i=0;i<parent.Count;i++) {
                uint next;
                if (!parent.TryGetValue(node,out next) || next==0) return 0;
                if (apps.Contains(next)) return next;
                node=next;
            }
            return 0;
        }
        private bool ValidChain(uint pid, uint root, int sessionId) {
            DateTime childStart=DateTime.MaxValue;
            try {
                uint node=pid;
                for (int i=0;i<=parent.Count;i++) {
                    using (Process current=Process.GetProcessById((int)node)) {
                        string expected=(node==root) ? "spotifast" : "soloist";
                        if (current.SessionId!=sessionId ||
                            !String.Equals(current.ProcessName,expected,StringComparison.OrdinalIgnoreCase) ||
                            current.HasExited) return false;
                        DateTime start=current.StartTime.ToUniversalTime();
                        if (start>childStart) return false; // PID re-use
                        childStart=start;
                    }
                    if (node==root) return true;
                    uint next;
                    if (!parent.TryGetValue(node,out next)) return false;
                    node=next;
                }
            } catch (ArgumentException) { return false; }
              catch (InvalidOperationException) { return false; }
              catch (System.ComponentModel.Win32Exception) { return false; }
            return false;
        }
        internal HashSet<uint> Verified(int sessionId,out string note) {
            HashSet<uint> result=new HashSet<uint>();
            uint chosenRoot=0;
            foreach (uint pid in parent.Keys) {
                uint root=Root(pid);
                if (root==0 || !ValidChain(pid,root,sessionId)) continue;
                if (chosenRoot!=0 && chosenRoot!=root) {
                    result.Clear();
                    note="Two distinct Spotifast apps own players. No volume change.";
                    return result;
                }
                chosenRoot=root;
                result.Add(pid);
            }
            if (parent.Count==0) note="Waiting for Soloist. Select This computer in Spotifast.";
            else if (result.Count==0) note="Soloist found, but its Spotifast parent could not be verified.";
            else note="Verified "+result.Count+" Soloist process(es) under Spotifast.";
            return result;
        }
    }


    // The game itself starts this worker. Follow that process, not a process
    // selected by taking the first name returned by the operating system.
    internal static int DirectParent(int ownPid) {
        IntPtr snap=CreateToolhelp32Snapshot(2,0);
        if (snap==new IntPtr(-1)) throw new System.ComponentModel.Win32Exception();
        try {
            Entry e=new Entry(); e.size=(uint)Marshal.SizeOf(typeof(Entry));
            if (Process32FirstW(snap,ref e)) {
                do { if (e.pid==(uint)ownPid) return (int)e.parent; }
                while (Process32NextW(snap,ref e));
            }
        } finally { CloseHandle(snap); }
        return 0;
    }

    public static HashSet<uint> Find(out string note) {
        IntPtr snap = CreateToolhelp32Snapshot(2,0);
        if (snap == new IntPtr(-1)) throw new System.ComponentModel.Win32Exception();
        Candidates found=new Candidates();
        try {
            Entry e=new Entry(); e.size=(uint)Marshal.SizeOf(typeof(Entry));
            if (!Process32FirstW(snap,ref e)) throw new InvalidOperationException("Unable to list running apps.");
            do { found.Add(e.pid,e.parent,e.name); } while (Process32NextW(snap,ref e));
        } finally { CloseHandle(snap); }
        using (Process self=Process.GetCurrentProcess()) return found.Verified(self.SessionId,out note);
    }
}

// Windows Core Audio interface declarations. Unused methods preserve slot order.
[ComImport,Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] internal class MMDevices { }
[ComImport,Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IDevices {
    [PreserveSig] int EnumAudioEndpoints(int flow,uint states,out IDeviceList list);
}
[ComImport,Guid("0BD7A1BE-7A1A-44DB-8397-CC5392387B5E"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IDeviceList {
    [PreserveSig] int GetCount(out uint count);
    [PreserveSig] int Item(uint which,out IDevice device);
}
[ComImport,Guid("D666063F-1587-4E43-81F1-B948E807363F"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IDevice {
    [PreserveSig] int Activate(ref Guid iid,uint clsctx,IntPtr options,[MarshalAs(UnmanagedType.IUnknown)] out object instance);
}
[ComImport,Guid("77AA99A0-1BD6-484F-8BC7-2C654C9A9B6F"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IManager {
    [PreserveSig] int GetAudioSessionControl(IntPtr id,uint flags,out IntPtr output);
    [PreserveSig] int GetSimpleAudioVolume(IntPtr id,uint flags,out IntPtr output);
    [PreserveSig] int GetSessionEnumerator(out ISessions list);
}
[ComImport,Guid("E2F5BB11-0570-40CA-ACDD-3AA01277DEE8"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface ISessions {
    [PreserveSig] int GetCount(out int count);
    [PreserveSig] int GetSession(int index,out IControl session);
}
[ComImport,Guid("F4B1A599-7266-4319-A8CA-E70ACB11E8CD"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IControl {
    [PreserveSig] int GetState(out int state);
}
[ComImport,Guid("BFB7FF88-7239-4FC9-8FA2-07C950BE9C6D"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IControl2 {
    [PreserveSig] int GetState(out int state);
    [PreserveSig] int GetDisplayName(out IntPtr s);
    [PreserveSig] int SetDisplayName(IntPtr s,IntPtr c);
    [PreserveSig] int GetIconPath(out IntPtr s);
    [PreserveSig] int SetIconPath(IntPtr s,IntPtr c);
    [PreserveSig] int GetGroupingParam(out Guid g);
    [PreserveSig] int SetGroupingParam(ref Guid g,IntPtr c);
    [PreserveSig] int RegisterAudioSessionNotification(IntPtr callback);
    [PreserveSig] int UnregisterAudioSessionNotification(IntPtr callback);
    [PreserveSig] int GetSessionIdentifier(out IntPtr s);
    [PreserveSig] int GetSessionInstanceIdentifier([MarshalAs(UnmanagedType.LPWStr)] out string s);
    [PreserveSig] int GetProcessId(out uint pid);
}
[ComImport,Guid("87CE5498-68D6-44E5-9215-6DA47EF883D8"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IVolume {
    [PreserveSig] int SetMasterVolume(float level,IntPtr context);
    [PreserveSig] int GetMasterVolume(out float level);
    [PreserveSig] int SetMute(int mute,IntPtr context);
    [PreserveSig] int GetMute(out int mute);
}

internal sealed class Mixer {
    // -40 dB, a deliberately small nonzero Windows session level.
    // No endpoint volume, player controls or mute flags are written.
    internal const float Quiet = 0.01f;
    internal const float ExtraQuiet = 0.001f;
    internal float Target = Quiet;
    private HashSet<uint> verified=new HashSet<uint>();
    private readonly SortedSet<uint> owners=new SortedSet<uint>();
    private int shared;
    private int reducedNow;
    internal string Scan = "Waiting for a scan.";
    private bool prepare;
    private bool inspecting;
    private int louder;
    private int inactive;
    internal static bool Eligible(HashSet<uint> matches, uint pid, int pidResult, int stateResult, int state, bool early=false) {
        // Inactive (0) still has a stream. Expired (2) does not.
        return pidResult==0 && stateResult==0 && (state==1 || (early && state==0))
            && pid!=0 && matches.Contains(pid);
    }
    private sealed class Held {
        internal uint processId;
        internal IControl handle;
        internal IVolume volume;
        internal float original, applied;
    }
    private readonly Dictionary<string,Held> held = new Dictionary<string,Held>();
    private int active, muted, low, unreadable;
    internal int Count { get { return reducedNow; } }
    internal bool SawMuted {get{return muted>0;}}
    internal bool IsPrepared(uint pid){
        return prepare && owners.Contains(pid) && !ManualChange && shared==0 && muted==0 &&
            active+inactive>0 && reducedNow+low==active+inactive;
    }
    // Recheck mute and session ownership just before any in-app change.
    internal bool Recheck(uint pid){
        if(!IsPrepared(pid))return false;
        foreach(Held h in held.Values){
            if(h.processId!=pid)continue;
            float value; int mute,state;
            if(h.handle.GetState(out state)!=0)return false;
            if(state==2)continue;
            if(h.volume.GetMasterVolume(out value)!=0 || !Same(value,h.applied) ||
               h.volume.GetMute(out mute)!=0 || mute!=0)return false;
        }
        return true;
    }
    internal bool NeedsPause(uint pausedPid,bool busy){
        foreach(Held h in held.Values){
            float v; int m,state;
            try {
                if(h.volume.GetMasterVolume(out v)!=0 || !Same(v,h.applied))continue;
                if(h.volume.GetMute(out m)!=0 || h.handle.GetState(out state)!=0)continue;
                if(state!=2 && !VolumePolicy.CanRelease(true,state==0,h.processId==pausedPid,m!=0,busy))return true;
            } catch { }
        }
        return false;
    }
    internal bool HasSaved { get { return held.Count>0; } }
    internal int Changes;
    internal bool ManualChange;
    internal bool RestoreWarning;
    internal string Latest = "No volume changes yet.";
    private static void Release(object obj) {
        if (obj != null && Marshal.IsComObject(obj)) Marshal.ReleaseComObject(obj);
    }
    internal static bool Same(float a,float b) { return Math.Abs(a-b)<0.00001f; }
    internal static bool CanLower(float original, int mute, float target=Quiet) {
        return mute==0 && target>0f && original>target && original<=1f;
    }
    internal void Restore(HashSet<uint> keep=null,uint pausedPid=0,bool busy=false) {
        int restored=0, kept=0, failed=0, skipped=0;
        if (held.Count==0) { reducedNow=0; return; }
        foreach (string id in new List<string>(held.Keys)) {
            Held h=held[id];
            if (keep!=null && keep.Contains(h.processId)) continue;
            try {
                float current; int state,m;
                if (h.volume.GetMasterVolume(out current) != 0) failed++;
                else if (!Same(current,h.applied)) kept++;
                else if (h.handle.GetState(out state)!=0 || h.volume.GetMute(out m)!=0) failed++;
                else if (!VolumePolicy.CanRelease(true,state==0 || state==2,h.processId==pausedPid,m!=0,busy)) skipped++;
                else if (h.volume.SetMasterVolume(h.original,IntPtr.Zero) == 0) restored++;
                else failed++;
            } catch { failed++; }
            finally { held.Remove(id); Release(h.handle); }
        }
        if (restored+kept+failed+skipped>0) Latest = DateTime.Now.ToString("HH:mm:ss")+"   Restored "+restored+"   |   Manual changes kept "+kept+"   |   Unavailable "+failed+"   |   Not raised during playback "+skipped;
        if (failed!=0 || skipped!=0) RestoreWarning=true;
        reducedNow=0;
    }
    private void Visit(IControl c,ref bool acquired) {
        int state; uint pid;
        IControl2 detail = c as IControl2;
        if (detail==null) return;
        int pidResult=detail.GetProcessId(out pid);
        if (!verified.Contains(pid)) return;
        int stateResult=c.GetState(out state);
        if (pidResult>0 && stateResult==0 && (state==1 || (prepare && state==0))) shared++;
        if (!Eligible(verified,pid,pidResult,stateResult,state,prepare)) return;
        if (state==1) active++; else inactive++;
        owners.Add(pid);
        string id; float v; int mute;
        IVolume volume=c as IVolume;
        if (volume==null || detail.GetSessionInstanceIdentifier(out id)!=0 || String.IsNullOrEmpty(id) ||
            volume.GetMasterVolume(out v)!=0 || volume.GetMute(out mute)!=0) { unreadable++; return; }
        if(inspecting){
            if(mute!=0 || v<=0f)muted++;
            else if(v<=Quiet)low++;
            else louder++;
            return;
        }
        Held previous;
        if (held.TryGetValue(id,out previous)) {
            if (!Same(v,previous.applied)) ManualChange=true;
            else if (mute==0) reducedNow++;
            if (mute!=0) muted++;
            return;
        }
        if (mute!=0 || v==0f) { muted++; return; }
        if (!CanLower(v,mute,Target)) { low++; return; }
        if (ManualChange) return;
        Held h=new Held { handle=c, volume=volume, original=v, applied=Target, processId=pid };
        if (volume.SetMasterVolume(Target,IntPtr.Zero)!=0) { unreadable++; return; }
        // Retain the original level even if the subsequent read-back fails.
        held.Add(id,h);
        acquired=true;
        float applied;
        int readResult=volume.GetMasterVolume(out applied);
        if (readResult!=0 || !Same(applied,Target)) {
            if (readResult==0 && applied==0f) h.applied=0f;
            throw new InvalidOperationException("Could not verify the reduced Soloist level.");
        }
        h.applied=applied;
        Changes++; reducedNow++;
        Latest=DateTime.Now.ToString("HH:mm:ss")+"   Lowered Soloist PID "+pid+"   |   Previous level "+v.ToString("P1");
    }
    private void Device(IDevice device) {
        object manager=null;
        ISessions sessions=null;
        try {
            Guid iid=typeof(IManager).GUID;
            if (device.Activate(ref iid,23,IntPtr.Zero,out manager)!=0) { unreadable++; return; }
            if (((IManager)manager).GetSessionEnumerator(out sessions)!=0) { unreadable++; return; }
            int n;
            if (sessions.GetCount(out n)!=0) { unreadable++; return; }
            for (int i=0;i<n;i++) {
                IControl c=null;
                bool retained=false;
                try {
                    if (sessions.GetSession(i,out c)==0 && c!=null) Visit(c,ref retained);
                } finally { if (!retained) Release(c); }
            }
        } finally { Release(sessions); Release(manager); }
    }
    private void EnumerateOutputs(){
        IDevices devices=(IDevices)new MMDevices();
        IDeviceList list=null;
        try {
            Marshal.ThrowExceptionForHR(devices.EnumAudioEndpoints(0,1,out list));
            uint count;
            Marshal.ThrowExceptionForHR(list.GetCount(out count));
            for(uint i=0;i<count;i++) {
                IDevice device=null;
                try {
                    if (list.Item(i,out device)==0 && device!=null) Device(device);
                } catch(COMException) { unreadable++; }
                finally { Release(device); }
            }
        } finally { Release(list); Release(devices); }
    }
    internal static bool Inspect(HashSet<uint> players,uint owner,out string summary,out bool prepared){
        Mixer probe=new Mixer();
        probe.prepare=true;probe.inspecting=true;probe.verified=players;
        probe.EnumerateOutputs();
        prepared=false;
        summary="Windows audio sessions active "+probe.active+", idle "+probe.inactive+
            ", muted/zero "+probe.muted+", shared "+probe.shared+". ";
        if(probe.active+probe.inactive==0){summary+="No usable session yet.";return false;}
        if(!probe.owners.Contains(owner)){summary+="Audio and local API owners differ.";return false;}
        if(probe.muted>0 || probe.shared>0 || probe.low+probe.louder!=probe.active+probe.inactive){
            summary+="Muted, shared or unresolved session.";return false;
        }
        prepared=probe.louder==0;
        summary+="The local API and Windows audio owner match.";
        return true;
    }
    internal string Update(HashSet<uint> candidates,bool early=false) {
        if (candidates==null || candidates.Count==0) throw new ArgumentException("No matching player.");
        prepare=early;
        bool expired=false;
        foreach (Held h in held.Values) if (!candidates.Contains(h.processId)) expired=true;
        // A disappearing helper process must not make a surviving session
        // briefly return to full level.
        if (expired) Restore(candidates);
        verified=candidates; inactive=active=muted=low=unreadable=shared=reducedNow=0;
        owners.Clear();
        Scan="Soloist processes: "+candidates.Count+"   |   Checking Windows sessions...";
        EnumerateOutputs();
        string ids=owners.Count==0 ? "-" : String.Join(", ",owners);
        Scan="Last scan: "+verified.Count+" Soloist   |   Active: "+active+
            (prepare ? "   |   Idle: "+inactive : "")+"   |   PID: "+ids;
        if (active+inactive==0 && shared>0) return "Windows reports a shared session. Its volume was left alone.";
        if (prepare && active+inactive==0) return unreadable>0 ?
            "No session found. Check the Windows output device." :
            "No session yet. At low listening volume, briefly play and pause in Soloist before tuning in.";
        if (prepare && reducedNow>0) {
            if (reducedNow+low<active+inactive || shared>0)
                return "Some Soloist sessions could not be prepared. Check Windows Volume mixer.";
            return "Soloist prepared at "+Target.ToString("P1")+". Leave this mode on when you tune in.";
        }
        if (active+inactive==0) return unreadable>0 ? "No match. Some Windows outputs were unavailable." : "Waiting for an active Soloist audio session.";
        if (reducedNow>0) return "Soloist reduced. Test the Custom volume in the car.";
        if (muted>0) return "Soloist is muted or at zero. The helper leaves that unchanged.";
        if (low>0) return "Already at or below the selected level. No change needed.";
        return "Windows did not allow a change to the Soloist session.";
    }
}
