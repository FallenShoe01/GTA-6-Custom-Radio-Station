// Only consider runtime discovery files for Spotifast's managed Soloist.
// No device transfer, remote service, command line inspection or credential files.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Net;
using System.Runtime.InteropServices;

internal sealed class PlayerEndpoint {
    internal static string Diagnostic="No verified Soloist parent chain.";
    internal readonly uint Pid;
    internal readonly int Port;
    private readonly long born;
    private PlayerEndpoint(uint pid,int port){
        Pid=pid;Port=port;
        using(Process p=Process.GetProcessById((int)pid))born=p.StartTime.ToUniversalTime().Ticks;
    }
    // Check the exact documented ws.port against Windows' local listener owner.
    // No network requests are made by discovery. Only IPv4 localhost is supported.
    [DllImport("iphlpapi.dll")]
    private static extern uint GetExtendedTcpTable(IntPtr buffer,ref int length,bool sorted,int family,int table,uint reserved);
    private static uint LocalOwner(int port){
        int length=0;
        const int IPv4=2, ListenersWithPid=3;
        if(GetExtendedTcpTable(IntPtr.Zero,ref length,false,IPv4,ListenersWithPid,0)!=122 ||
           length<4 || length>16777216)return 0;
        IntPtr buffer=Marshal.AllocHGlobal(length);
        try {
            if(GetExtendedTcpTable(buffer,ref length,false,IPv4,ListenersWithPid,0)!=0)return 0;
            int count=Marshal.ReadInt32(buffer);
            if(count<0 || count>(length-4)/24)return 0;
            uint owner=0;
            for(int i=0;i<count;i++){
                int row=4+i*24;
                if(Marshal.ReadInt32(buffer,row+4)!=0x0100007f)continue;
                int n=Marshal.ReadByte(buffer,row+8)*256+Marshal.ReadByte(buffer,row+9);
                if(port!=n)continue;
                if(owner!=0)return 0;
                owner=(uint)Marshal.ReadInt32(buffer,row+20);
            }
            return owner;
        } finally {Marshal.FreeHGlobal(buffer);}
    }
    internal bool Matches(HashSet<uint> pids){
        if(!pids.Contains(Pid) || LocalOwner(Port)!=Pid)return false;
        using(Process p=Process.GetProcessById((int)Pid))
            return !p.HasExited && p.StartTime.ToUniversalTime().Ticks==born;
    }
    internal static bool Local(string addr,string text,out int port){
        port=0;
        return addr.Trim()=="127.0.0.1" && Int32.TryParse(text.Trim(),NumberStyles.None,CultureInfo.InvariantCulture,out port)
              && port>0 && port<=65535;
    }
    private static string Runtime(string folder,string name){
        FileInfo f=new FileInfo(Path.Combine(folder,name));
        if(!f.Exists || (f.Attributes&FileAttributes.ReparsePoint)!=0 || f.Length>64)return "";
        return File.ReadAllText(f.FullName);
    }
    private static void Collect(string folder,int depth,HashSet<int> ports) {
        try {
            DirectoryInfo d=new DirectoryInfo(folder);
            if(!d.Exists || (d.Attributes&FileAttributes.ReparsePoint)!=0)return;
            int port;
            if(Local(Runtime(folder,"ws.addr"),Runtime(folder,"ws.port"),out port))ports.Add(port);
            if(depth<=0)return;
            int seen=0;
            foreach(DirectoryInfo dir in d.EnumerateDirectories()){
                if(++seen>128)break;
                string lower=dir.Name.ToLowerInvariant();
                if(lower=="cache" || lower=="settings" || lower=="audio-cache" || lower=="storage")continue;
                Collect(dir.FullName,depth-1,ports);
            }
        }catch(IOException){}catch(UnauthorizedAccessException){}
    }
    internal static PlayerEndpoint Find(HashSet<uint> pids){
        if(pids.Count==0)return null;
        HashSet<string> folders=new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        folders.Add(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),@"paolino\spotifast\data\soloist\accounts"));
        // A portable installation keeps builds and accounts in a shared Soloist folder.
        foreach(uint pid in pids){
            try {
                using(Process p=Process.GetProcessById((int)pid)){
                    DirectoryInfo d=new FileInfo(p.MainModule.FileName).Directory;
                    for(int i=0;d!=null && i<8;i++,d=d.Parent)
                        if(String.Equals(d.Name,"soloist",StringComparison.OrdinalIgnoreCase)){
                            folders.Add(Path.Combine(d.FullName,"accounts"));break;
                        }
                }
            }catch(System.ComponentModel.Win32Exception){}catch(InvalidOperationException){}catch(ArgumentException){}
        }
        HashSet<int> ports=new HashSet<int>();
        foreach(string root in folders)Collect(root,3,ports);
        Diagnostic=ports.Count==0?"No supported ws.addr and ws.port pair in the managed accounts folders.":
            "Found a local API marker without a matching Soloist listener.";
        PlayerEndpoint result=null;
        foreach(int port in ports){
            uint pid=LocalOwner(port);
            if(pid==0 || !pids.Contains(pid))continue;
            if(result!=null){Diagnostic="Multiple local Soloist endpoints.";return null;}
            result=new PlayerEndpoint(pid,port);
        }
        return result;
    }
}
