using System;
using System.IO;
using System.Text;
using System.Globalization;
using System.Collections.Generic;

internal sealed class SoloistOptions {
    internal const string MutexName=@"Local\SpotifastSoloistRadioLevel_v1";
    internal const int Unmanaged=0, Limit=1, Fixed=2;
    internal bool Enabled=true, Restore=true;
    internal int Mode=Limit, Target=75;
    internal static readonly string[] Modes={"unmanaged","limit","fixed"};
    private static readonly string[] Keys={"soloist_prepare_early","soloist_volume_mode","soloist_game_volume","soloist_restore_volume"};
    private readonly HashSet<string> present=new HashSet<string>(StringComparer.OrdinalIgnoreCase);
    internal static SoloistOptions Read(byte[] bytes) {
        if(bytes==null || bytes.Length==0)throw new InvalidDataException("Empty radio.ini.");
        string text=Encoding.UTF8.GetString(bytes).TrimStart((char)0xFEFF);
        if(text.IndexOf('\0')>=0)throw new InvalidDataException("Use a text radio.ini in UTF-8 or ANSI.");
        SoloistOptions opt=new SoloistOptions();
        using(StringReader input=new StringReader(text)){
            string line;
            while((line=input.ReadLine())!=null){
                int comment=line.IndexOfAny(new char[]{';','#'});
                if(comment>=0)line=line.Substring(0,comment);
                int split=line.IndexOf('=');
                string key=(split<0?line:line.Substring(0,split)).Trim().ToLowerInvariant();
                int idx=Array.IndexOf(Keys,key);
                if(idx<0)continue;
                if(!opt.present.Add(key))throw new InvalidDataException("Duplicate "+key+" in radio.ini.");
                string v=split<0?"":line.Substring(split+1).Trim().ToLowerInvariant();
                if(idx==1){
                    opt.Mode=Array.IndexOf(Modes,v);
                    if(opt.Mode<0)throw new InvalidDataException("Choose limit, fixed or unmanaged for "+key+".");
                }else if(idx==2){
                    if(!Int32.TryParse(v,NumberStyles.None,CultureInfo.InvariantCulture,out opt.Target) || opt.Target>100 || opt.Target<0)
                        throw new InvalidDataException("Choose a whole percentage from 0 through 100 for "+key+".");
                }else{
                    if(v!="0" && v!="1")throw new InvalidDataException("Use 0 or 1 for "+key+".");
                    if(idx==0)opt.Enabled=v=="1";
                    if(idx==3)opt.Restore=v=="1";
                }
            }
        }
        return opt;
    }

    internal static void Require(bool ok){
        if(!ok)throw new InvalidOperationException("Soloist self-test failed.");
    }
    internal static void Check(){
        byte[] a=Encoding.UTF8.GetBytes("\uFEFF; soloist_prepare_early=0\r\nmode=wheel\nmusic_boost=0\nstation_name=Test");
        SoloistOptions def=Read(a);
        Require(def.Enabled && def.Mode==Limit && def.Target==75 && def.Restore);
        SoloistOptions saved=Read(Encoding.ASCII.GetBytes(" Soloist_Prepare_Early = 0 ; keep\nsoloist_show_window=1\nsoloist_game_volume = 43 # old\nsoloist_volume_mode=FiXeD\nsoloist_restore_volume=0\nsoloist_settings_hotkey=1\n"));
        Require(!saved.Enabled && !saved.Restore && saved.Target==43 && saved.Mode==Fixed);
        foreach(string value in new string[]{"","soloist_game_volume=101","soloist_game_volume=-1","soloist_volume_mode=other","soloist_prepare_early=0\nSoloist_Prepare_Early=1","soloist_restore_volume=2"}){
            try { Read(Encoding.ASCII.GetBytes(value)); }
            catch(InvalidDataException){continue;}
            throw new InvalidOperationException("Accepted an invalid option.");
        }
    }
}
