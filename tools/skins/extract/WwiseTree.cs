// Wwise hierarchy dump for one event: containers, switch groups, switch values and the wem ids
// under each. Wwise stores names only as FNV hashes, so ids print as hashes unless they match a
// name from the optional vocabulary file.
using System.Reflection;
using System.Text;
using CUE4Parse.UE4.Wwise;
using CUE4Parse.UE4.Wwise.Objects;
using CUE4Parse.UE4.Wwise.Objects.Actions;
using CUE4Parse.UE4.Wwise.Objects.HIRC;
using CUE4Parse.UE4.Wwise.Objects.HIRC.Containers;

internal static class WwiseTree
{
    public static Dictionary<uint, string> LoadVocabulary(string? path)
    {
        var names = new Dictionary<uint, string>();
        if (path == null || !File.Exists(path)) return names;
        foreach (var line in File.ReadAllLines(path))
        {
            var name = line.Trim();
            if (name.Length > 0) names[WwiseFnv.GetHash(name)] = name;
        }
        return names;
    }

    // Property bundle of a hierarchy node (volume, pitch, filters), printed as id=value with ranges.
    // Wwise property ids (v14x banks): 0 volume dB, 1 LFE, 2 pitch cents, 3 low pass, 4 high pass, 5 bus volume,
    // 6 make-up gain, 7 priority. The ids are raw here; the names are only a reading aid.
    static string Props(Hierarchy hierarchy)
    {
        var data = hierarchy.Data;
        var node = data as BaseHierarchy ?? data?.GetType().GetField("BaseParams")?.GetValue(data) as BaseHierarchy;
        if (node == null) return "";
        var parts = new List<string>();
        foreach (var prop in node.PropBundle.Props) parts.Add($"p{prop.Id}={prop.Value.Value}");
        foreach (var range in node.PropBundle.PropRanges) parts.Add($"r{range.Id}=[{range.Min.Value}..{range.Max.Value}]");
        parts.Add($"bus={node.OverrideBusId} parent={node.DirectParentId}");
        return " {" + string.Join(" ", parts) + "}";
    }

    public static string Dump(WwiseProvider wwise, uint eventId, Dictionary<uint, string> names)
    {
        var lookup = typeof(WwiseProvider).GetMethod("GetHierarchiesById", BindingFlags.NonPublic | BindingFlags.Instance)
            ?? throw new InvalidOperationException("GetHierarchiesById not found");
        IEnumerable<Hierarchy> Find(uint id) => (IEnumerable<Hierarchy>)lookup.Invoke(wwise, [id])!;
        string Name(uint id) => names.TryGetValue(id, out var n) ? $"{n}({id})" : id.ToString();

        var text = new StringBuilder();
        var seen = new HashSet<uint>();
        void Walk(uint id, int depth)
        {
            var pad = new string(' ', depth * 2);
            var any = false;
            foreach (var hierarchy in Find(id))
            {
                any = true;
                switch (hierarchy.Data)
                {
                    case HierarchyEvent e:
                        text.AppendLine($"{pad}event {id}");
                        foreach (var action in e.EventActionIds) Walk(action, depth + 1);
                        break;
                    case HierarchyEventAction a:
                        if (a.ActionData is CAkActionSetSwitch set)
                            text.AppendLine($"{pad}set-switch group={Name(set.SwitchGroupId)} value={Name(set.SwitchStateId)}");
                        else
                        {
                            text.AppendLine($"{pad}action {a.EventActionType} -> {a.ReferencedId}");
                            Walk(a.ReferencedId, depth + 1);
                        }
                        break;
                    case HierarchySwitchContainer s:
                        text.AppendLine($"{pad}switch-container {id} group={Name(s.GroupId)} default={Name(s.DefaultSwitch)}{Props(hierarchy)}");
                        foreach (var package in s.SwitchPackages)
                        {
                            text.AppendLine($"{pad}  value {Name(package.SwitchId)}");
                            foreach (var node in package.NodeIds ?? []) Walk(node, depth + 2);
                        }
                        break;
                    case HierarchyRandomSequenceContainer r:
                        text.AppendLine($"{pad}random-sequence {id}{Props(hierarchy)}");
                        foreach (var child in r.ChildIds) Walk(child, depth + 1);
                        break;
                    case HierarchyLayerContainer l:
                        text.AppendLine($"{pad}layer {id}{Props(hierarchy)}");
                        foreach (var child in l.ChildIds) Walk(child, depth + 1);
                        break;
                    case HierarchySoundSfxVoice sound:
                        text.AppendLine($"{pad}sound {id} wem={sound.Source.SourceId}{Props(hierarchy)}");
                        break;
                    default:
                        text.AppendLine($"{pad}{hierarchy.Type} {id}{Props(hierarchy)}");
                        break;
                }
            }
            if (!any) text.AppendLine($"{pad}missing {id}");
        }
        Walk(eventId, 0);
        return text.ToString();
    }

    // Writes <outDir>/<wemId>.wem for every id, reading the provider caches that ExtractAudioEventSounds fills.
    public static int WriteWems(WwiseProvider wwise, IEnumerable<uint> ids, string outDir)
    {
        const BindingFlags flags = BindingFlags.NonPublic | BindingFlags.Instance;
        var encoded = typeof(WwiseProvider).GetField("_wwiseEncodedMedia", flags)!.GetValue(wwise)!;
        var loose = typeof(WwiseProvider).GetField("_looseWemFilesLookup", flags)!.GetValue(wwise)!;
        Directory.CreateDirectory(outDir);
        var written = 0;
        foreach (var id in ids.Distinct())
        {
            object? source = null;
            var looseTry = loose.GetType().GetMethod("TryGetValue")!;
            var args = new object?[] { id, null };
            if ((bool)looseTry.Invoke(loose, args)!) source = args[1];
            else
            {
                args = [id.ToString(), null];
                if ((bool)encoded.GetType().GetMethod("TryGetValue")!.Invoke(encoded, args)!) source = args[1];
            }
            if (source == null) continue;
            var data = (byte[])source.GetType().GetMethod("GetData")!.Invoke(source, null)!;
            File.WriteAllBytes(Path.Combine(outDir, id + ".wem"), data);
            written++;
        }
        return written;
    }
}
