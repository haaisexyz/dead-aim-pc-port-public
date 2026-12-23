// Resident Evil: Dead AIM by haaisexyz — launcher
//
// The game is NOT included. The player points the launcher at their own disc image of
// Resident Evil: Dead Aim (USA, SLUS-20669); the launcher checks it, stores the path in
// config\rda.ini (disc=) and starts bin\rda_jogo.exe.
//
// Build (no extra dependencies, uses the C# compiler that ships with Windows):
//   C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe /nologo /target:winexe /optimize
//     /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll /r:System.Web.Extensions.dll
//     /win32icon:runtime\rda.ico /out:"Resident Evil Dead Aim.exe" launcher\Launcher.cs
//   (or run launcher\build.cmd)
//
// After the player chooses Prepare the game, the launcher downloads the
// build tools from their official sources (python.org, PyPI, WinLibs on GitHub; SHA-256 checked),
// then runs tools\build.py, which reads the executable from the player's own disc image. Nothing
// from the game is shipped with the launcher.
//
// Everything on screen is drawn here (no images from the game): night sea, rain, a liner on the
// horizon and the disc status shown like the game's ECG condition monitor.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Security.Cryptography;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using System.Xml;

// Version information shown in the file properties (also keeps antivirus heuristics calmer).
[assembly: System.Reflection.AssemblyTitle("Resident Evil: Dead Aim PC port launcher")]
[assembly: System.Reflection.AssemblyDescription("Launcher for the fan-made Resident Evil: Dead Aim PC port. Checks the player's own disc image, prepares and starts the game.")]
[assembly: System.Reflection.AssemblyCompany("haaisexyz")]
[assembly: System.Reflection.AssemblyProduct("Resident Evil: Dead Aim PC port")]
[assembly: System.Reflection.AssemblyCopyright("MIT License, haaisexyz")]
[assembly: System.Reflection.AssemblyVersion("1.3.4.0")]
[assembly: System.Reflection.AssemblyFileVersion("1.3.4.0")]
[assembly: System.Reflection.AssemblyInformationalVersion("1.3.4")]

static class Program
{
    [DllImport("user32.dll")] static extern bool SetProcessDPIAware();

    [STAThread]
    static int Main(string[] args)
    {
        if (args.Length == 2 && args[0] == "--check")
        {   // test helper: checks a disc image without opening the window (exit code 0 = right game)
            string vol; string why = Disc.Check(args[1], out vol);
            Console.WriteLine(why ?? ("OK: " + Disc.Serial + " (volume " + vol + ")"));
            return why == null ? 0 : 1;
        }
        ServicePointManager.SecurityProtocol = (SecurityProtocolType)3072;   // TLS 1.2
        if (args.Length == 2 && args[0] == "--check-update")
        {   // test helper: what the launcher of the given version would offer ("alpha 1.0.3")
            var u = ReleaseUpdate.Check(args[1]);
            if (u == null) { Console.WriteLine("no update"); return 1; }
            Console.WriteLine(u.Pretty + " | " + u.Headline + "\n" + u.Summary + "\n" + u.ZipUrl + " " + u.ZipSize + " sha256=" + u.ZipSha256);
            return 0;
        }
        try { SetProcessDPIAware(); } catch { }
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        Application.Run(new LauncherForm(args));
        return 0;
    }
}

// ------------------------------------------------------------------ updates
// The launcher asks GitHub for the public releases (no token needed). A newer release with a zip
// package can be installed from the launcher: the zip is downloaded, checked against the SHA-256
// GitHub publishes for it, unpacked and copied over the port's files (the player's settings, saves
// and the built game are never touched), with a backup of every replaced file so a failure puts
// everything back. Then the new launcher starts and rebuilds the game from the player's disc.
sealed class ReleaseUpdate
{
    const string Repo = "haaisexyz/dead-aim-pc-port-public";
    const string Releases = "https://github.com/" + Repo + "/releases";
    const string Api = "https://api.github.com/repos/" + Repo + "/releases?per_page=30";
    const string TagUrl = Releases + "/tag/";
    const string DownloadUrl = Releases + "/download/";
    static readonly Regex TagPattern = new Regex(
        @"\Av?([0-9]+\.[0-9]+\.[0-9]+)(?:-(alpha|beta|rc)(?:[.-]([0-9]+))?)?\z",
        RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

    readonly System.Version number;
    readonly int stage, revision;
    readonly string tag;

    // from the release notes: the "# " title and the first paragraph of the English part
    // (or the text of a <!-- launcher: ... --> comment, when the notes have one)
    public string Headline = "", Summary = "";
    // the zip package (null when only the release page is known)
    public string ZipUrl, ZipSha256;
    public long ZipSize;

    public string Label { get { return tag.TrimStart('v', 'V'); } }
    public string Url { get { return TagUrl + Uri.EscapeDataString(tag); } }
    public bool CanInstall { get { return ZipUrl != null && ZipSize > 0; } }
    // same style as the launcher's own version ("alpha 1.1.0")
    public string Pretty
    {
        get
        {
            string[] names = { "alpha ", "beta ", "rc ", "" };
            return names[stage] + number + (revision > 0 ? "." + revision : "");
        }
    }

    ReleaseUpdate(System.Version number, int stage, int revision, string tag)
    {
        this.number = number;
        this.stage = stage;
        this.revision = revision;
        this.tag = tag;
    }

    static ReleaseUpdate Parse(string tag)
    {
        if (string.IsNullOrEmpty(tag)) return null;
        var match = TagPattern.Match(tag);
        System.Version number;
        int revision = 0;
        if (!match.Success || !System.Version.TryParse(match.Groups[1].Value, out number) ||
            (match.Groups[3].Success && !int.TryParse(match.Groups[3].Value, out revision)))
            return null;

        int stage = 3;
        switch (match.Groups[2].Value.ToLowerInvariant())
        {
            case "alpha": stage = 0; break;
            case "beta": stage = 1; break;
            case "rc": stage = 2; break;
        }
        return new ReleaseUpdate(number, stage, revision, tag);
    }

    // A stable install never goes back to an alpha/beta/rc tag. The old alpha tags (up to 1.4.x)
    // have higher numbers than 1.0.0, so without this a 1.0 launcher would offer "alpha 1.4.4".
    bool OfferedTo(ReleaseUpdate installed) { return installed.stage < 3 || stage == 3; }

    bool IsNewerThan(ReleaseUpdate other)
    {
        int result = number.CompareTo(other.number);
        if (result != 0) return result > 0;
        if (stage != other.stage) return stage > other.stage;
        return revision > other.revision;
    }

    // The launcher calls the existing display/stamp format "alpha 0.0.19".
    static ReleaseUpdate Installed(string installedVersion)
    {
        int space = installedVersion.IndexOf(' ');
        return Parse(space < 0 ? installedVersion :
            installedVersion.Substring(space + 1) + "-" + installedVersion.Substring(0, space));
    }

    internal static ReleaseUpdate FindNewer(string installedVersion, Stream feed)
    {
        var current = Installed(installedVersion);
        if (current == null) return null;

        var document = new XmlDocument { XmlResolver = null };
        var settings = new XmlReaderSettings { DtdProcessing = DtdProcessing.Prohibit, MaxCharactersInDocument = 2 * 1024 * 1024 };
        using (var reader = XmlReader.Create(feed, settings)) document.Load(reader);
        var namespaces = new XmlNamespaceManager(document.NameTable);
        namespaces.AddNamespace("atom", "http://www.w3.org/2005/Atom");

        var newest = current;
        foreach (XmlElement link in document.SelectNodes("/atom:feed/atom:entry/atom:link[@rel='alternate']", namespaces))
        {
            string url = link.GetAttribute("href");
            if (!url.StartsWith(TagUrl, StringComparison.Ordinal)) continue;
            var candidate = Parse(Uri.UnescapeDataString(url.Substring(TagUrl.Length)));
            if (candidate != null && candidate.OfferedTo(current) && candidate.IsNewerThan(newest)) newest = candidate;
        }
        if (newest == current) return null;
        newest.Headline = "Version " + newest.Pretty;
        return newest;
    }

    // the GitHub releases API: notes, the zip and its SHA-256 digest
    static ReleaseUpdate FromApi(ReleaseUpdate current)
    {
        var request = (HttpWebRequest)WebRequest.Create(Api);
        request.UserAgent = "dead-aim-pc-port-launcher";
        request.Accept = "application/vnd.github+json";
        request.AutomaticDecompression = DecompressionMethods.GZip | DecompressionMethods.Deflate;
        request.Timeout = request.ReadWriteTimeout = 6000;
        string json;
        using (var response = request.GetResponse())
        using (var reader = new StreamReader(response.GetResponseStream(), Encoding.UTF8))
            json = reader.ReadToEnd();
        var list = new JavaScriptSerializer { MaxJsonLength = 16 * 1024 * 1024 }.DeserializeObject(json) as object[];
        if (list == null) throw new InvalidDataException("unexpected answer from GitHub");

        var newest = current;
        foreach (object item in list)
        {
            var release = item as Dictionary<string, object>;
            if (release == null || Flag(release, "draft")) continue;
            var candidate = Parse(Text(release, "tag_name"));
            if (candidate == null || !candidate.OfferedTo(current) || !candidate.IsNewerThan(newest)) continue;
            candidate.ReadNotes(Text(release, "body"));
            var assets = release.ContainsKey("assets") ? release["assets"] as object[] : null;
            if (assets != null)
                foreach (object a in assets)
                {
                    var asset = a as Dictionary<string, object>;
                    if (asset == null) continue;
                    string url = Text(asset, "browser_download_url"), digest = Text(asset, "digest");
                    if (!Text(asset, "name").EndsWith(".zip", StringComparison.OrdinalIgnoreCase) ||
                        !url.StartsWith(DownloadUrl, StringComparison.Ordinal)) continue;
                    long size;
                    try { size = Convert.ToInt64(asset["size"]); } catch { continue; }
                    candidate.ZipUrl = url;
                    candidate.ZipSize = size;
                    if (digest.StartsWith("sha256:", StringComparison.OrdinalIgnoreCase) && digest.Length == 7 + 64)
                        candidate.ZipSha256 = digest.Substring(7).ToLowerInvariant();
                    break;
                }
            newest = candidate;
        }
        return newest == current ? null : newest;
    }

    static string Text(Dictionary<string, object> d, string key)
    {
        object v; return d.TryGetValue(key, out v) && v is string ? (string)v : "";
    }
    static bool Flag(Dictionary<string, object> d, string key)
    {
        object v; return d.TryGetValue(key, out v) && v is bool && (bool)v;
    }

    void ReadNotes(string body)
    {
        var lines = (body ?? "").Replace("\r", "").Split('\n');
        foreach (var l in lines)
            if (l.StartsWith("# ")) { Headline = Clean(l.Substring(2)); break; }
        if (Headline.Length == 0) Headline = "Version " + Pretty;

        var custom = Regex.Match(body ?? "", @"<!--\s*launcher:\s*(.*?)-->", RegexOptions.Singleline);
        if (custom.Success) { Summary = Clean(custom.Groups[1].Value); return; }
        int start = 0;
        for (int i = 0; i < lines.Length; i++)
            if (lines[i].Trim().Equals("## English", StringComparison.OrdinalIgnoreCase)) { start = i + 1; break; }
        var paragraph = new StringBuilder();
        for (int i = start; i < lines.Length; i++)
        {
            string l = lines[i].Trim();
            bool skip = l.Length == 0 || l.StartsWith(">") || l.StartsWith("#") || l.StartsWith("|") ||
                        l.StartsWith("<") || l.StartsWith("---") || l.StartsWith("**[") || l.StartsWith("![");
            if (skip) { if (paragraph.Length > 0) break; continue; }
            paragraph.Append(l).Append(' ');
        }
        Summary = Clean(paragraph.ToString());
    }

    // markdown and emoji out (the launcher's fonts have no emoji)
    static string Clean(string s)
    {
        s = Regex.Replace(s, @"!\[[^\]]*\]\([^)]*\)", "");
        s = Regex.Replace(s, @"\[([^\]]*)\]\([^)]*\)", "$1");
        s = s.Replace("**", "").Replace("`", "").Replace("*", "");
        var sb = new StringBuilder();
        foreach (char ch in s)
        {
            if (char.IsSurrogate(ch) || (ch >= 0xFE00 && ch <= 0xFE0F) || ch == 0x200D || (ch >= 0x2600 && ch <= 0x27BF)) continue;
            sb.Append(ch);
        }
        return Regex.Replace(sb.ToString(), @"\s+", " ").Trim();
    }

    internal static ReleaseUpdate Check(string installedVersion)
    {
        var current = Installed(installedVersion);
        if (current == null) return null;
        try { return FromApi(current); }
        catch (Exception) { }   // offline, rate limit or a changed API: try the feed below
        try
        {
            // The public releases feed includes published prereleases and needs no GitHub token.
            var request = (HttpWebRequest)WebRequest.Create(Releases + ".atom");
            request.UserAgent = "dead-aim-pc-port-launcher";
            request.Accept = "application/atom+xml";
            request.AllowAutoRedirect = false;
            request.AutomaticDecompression = DecompressionMethods.GZip | DecompressionMethods.Deflate;
            request.Timeout = request.ReadWriteTimeout = 5000;
            using (var response = request.GetResponse())
            using (var feed = response.GetResponseStream())
                return FindNewer(installedVersion, feed);
        }
        catch (WebException) { return null; }
        catch (IOException) { return null; }
        catch (XmlException) { return null; }
    }
}

// Downloads and installs a release over the port's folder. Run() throws an exception whose message
// is shown to the player; on any failure the folder is left as it was.
sealed class Updater
{
    public const string LauncherName = "Resident Evil Dead Aim.exe";
    readonly string root;
    readonly ReleaseUpdate release;
    readonly Func<bool> cancelled;
    public volatile int Phase;      // 1 downloading, 2 installing
    public volatile int Pct;
    public volatile string Step = "";

    public Updater(string root, ReleaseUpdate release, Func<bool> cancelled)
    {
        this.root = root; this.release = release; this.cancelled = cancelled;
    }

    string Work { get { return System.IO.Path.Combine(root, ".update"); } }

    // removes what a finished update left (the old launcher is in the backup and may still be
    // running for a moment, so this retries)
    public static void Cleanup(string root)
    {
        string dir = System.IO.Path.Combine(root, ".update");
        for (int i = 0; i < 20 && Directory.Exists(dir); i++)
        {
            try { Directory.Delete(dir, true); return; }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
            Thread.Sleep(500);
        }
    }

    // A git checkout (the developer's folder) is never updated in place: the release copy would replace the
    // uncommitted source (it happened twice, on 2026-12-09 and 2026-12-11).
    public static bool IsDevFolder(string root)
    {
        string git = System.IO.Path.Combine(root, ".git");
        return Directory.Exists(git) || File.Exists(git);
    }

    public void Run()
    {
        if (!release.CanInstall) throw new InvalidOperationException("This release has no package to install.");
        if (IsDevFolder(root)) throw new InvalidOperationException("This folder is a development checkout (.git): it is not updated in place.");
        Directory.CreateDirectory(Work);
        LauncherForm.CheckSpace(root, release.ZipSize * 4 / (1 << 20) + 64);
        Phase = 1;
        string zip = Download();
        Phase = 2; Pct = 0;
        string staging = System.IO.Path.Combine(Work, "staging");
        if (Directory.Exists(staging)) Directory.Delete(staging, true);
        Unpack(zip, staging);
        if (!File.Exists(System.IO.Path.Combine(staging, LauncherName)) ||
            !File.Exists(System.IO.Path.Combine(staging, "tools", "build.py")))
            throw new InvalidDataException("The downloaded package is incomplete. Try again later.");
        if (Process.GetProcessesByName("rda_jogo").Length > 0)
            throw new IOException("Close the game before updating.");
        string buildDir = System.IO.Path.Combine(root, ".build");
        Directory.CreateDirectory(buildDir);
        using (LauncherForm.AcquireLock(buildDir, "launcher.lock"))
            Install(staging, System.IO.Path.Combine(Work, "backup-" + DateTime.UtcNow.Ticks));
        try { File.Delete(zip); Directory.Delete(staging, true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        Step = "Restarting"; Pct = 100;
    }

    string Download()
    {
        string file = System.IO.Path.Combine(Work, "update.zip"), part = file + ".part";
        for (int attempt = 1; ; attempt++)
        {
            try
            {
                Step = "Downloading";
                var request = (HttpWebRequest)WebRequest.Create(release.ZipUrl);
                request.UserAgent = "dead-aim-pc-port-launcher";
                request.AllowAutoRedirect = true;
                request.Timeout = 20000; request.ReadWriteTimeout = 30000;
                long got = 0, total = release.ZipSize;
                string hex;
                using (var response = request.GetResponse())
                using (var source = response.GetResponseStream())
                using (var target = File.Create(part))
                using (var sha = SHA256.Create())
                {
                    var buffer = new byte[1 << 16]; int n;
                    while ((n = source.Read(buffer, 0, buffer.Length)) > 0)
                    {
                        if (cancelled()) throw new OperationCanceledException();
                        got += n;
                        if (got > total) throw new InvalidDataException("the package is larger than announced");
                        target.Write(buffer, 0, n); sha.TransformBlock(buffer, 0, n, null, 0);
                        Pct = (int)(100 * got / total);
                        Step = "Downloading  ·  " + Mb(got) + " of " + Mb(total) + " MB";
                    }
                    sha.TransformFinalBlock(buffer, 0, 0);
                    hex = BitConverter.ToString(sha.Hash).Replace("-", "").ToLowerInvariant();
                }
                if (got != total) throw new IOException("the download was cut short");
                if (release.ZipSha256 != null && hex != release.ZipSha256)
                    throw new InvalidDataException("the package did not pass the integrity check");
                if (File.Exists(file)) File.Delete(file);
                File.Move(part, file);
                return file;
            }
            catch (Exception e)
            {
                try { File.Delete(part); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                if (e is OperationCanceledException || cancelled()) throw new OperationCanceledException();
                if (attempt >= 3) throw new Exception("Could not download the update (" + e.Message + "). Check your internet connection and try again.");
                Step = "Connection problem, trying again (" + (attempt + 1) + " of 3)";
                Thread.Sleep(2500);
            }
        }
    }

    static string Mb(long bytes) { return (bytes / 1048576.0).ToString("0.0", System.Globalization.CultureInfo.InvariantCulture); }

    void Unpack(string zip, string dir)
    {
        Step = "Unpacking";
        string full = System.IO.Path.GetFullPath(dir) + System.IO.Path.DirectorySeparatorChar;
        using (var z = ZipFile.OpenRead(zip))
        {
            int i = 0, n = Math.Max(1, z.Entries.Count);
            foreach (var e in z.Entries)
            {
                i++;
                if (cancelled()) throw new OperationCanceledException();
                string dest = System.IO.Path.GetFullPath(System.IO.Path.Combine(dir, e.FullName));
                if (!dest.StartsWith(full, StringComparison.OrdinalIgnoreCase)) continue;   // never outside the folder
                if (e.FullName.EndsWith("/")) { Directory.CreateDirectory(dest); continue; }
                Directory.CreateDirectory(System.IO.Path.GetDirectoryName(dest));
                e.ExtractToFile(dest, true);
                Pct = 40 * i / n;
            }
        }
    }

    // the player's own files: never replaced by an update
    static bool Protected(string rel)
    {
        rel = rel.Replace('/', '\\');
        foreach (var d in new[] { ".build\\", ".update\\", ".git\\", "bin\\", "saves\\", "disco\\", "logs\\" })
            if (rel.StartsWith(d, StringComparison.OrdinalIgnoreCase)) return true;
        foreach (var f in new[] { "config\\rda.ini", "config\\launcher.ini" })
            if (rel.Equals(f, StringComparison.OrdinalIgnoreCase)) return true;
        return rel.EndsWith(".iso", StringComparison.OrdinalIgnoreCase);
    }

    void Install(string staging, string backup)
    {
        Step = "Installing";
        string full = System.IO.Path.GetFullPath(staging).TrimEnd('\\') + "\\";
        var files = Directory.GetFiles(staging, "*", SearchOption.AllDirectories);
        var done = new List<KeyValuePair<string, string>>();   // installed file, its backup (or null)
        try
        {
            for (int i = 0; i < files.Length; i++)
            {
                Pct = 40 + 60 * (i + 1) / files.Length;
                string rel = files[i].Substring(full.Length);
                if (Protected(rel)) continue;
                string dest = System.IO.Path.Combine(root, rel), old = null;
                if (File.Exists(dest))
                {
                    if (SameContent(files[i], dest)) continue;   // untouched files keep their dates (no needless rebuild)
                    old = System.IO.Path.Combine(backup, rel);
                    Directory.CreateDirectory(System.IO.Path.GetDirectoryName(old));
                    File.SetAttributes(dest, FileAttributes.Normal);
                    File.Move(dest, old);   // also works for the running launcher
                }
                else Directory.CreateDirectory(System.IO.Path.GetDirectoryName(dest));
                done.Add(new KeyValuePair<string, string>(dest, old));
                File.Copy(files[i], dest);
                // newer than anything built from the old version, so the build recompiles it
                File.SetLastWriteTimeUtc(dest, DateTime.UtcNow);
            }
        }
        catch (Exception e)
        {
            for (int j = done.Count - 1; j >= 0; j--)
            {
                try
                {
                    if (File.Exists(done[j].Key)) File.Delete(done[j].Key);
                    if (done[j].Value != null) File.Move(done[j].Value, done[j].Key);
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            if (e is UnauthorizedAccessException)
                throw new Exception("Windows did not allow the port's folder to be changed. Move the port to a folder of your own (not Program Files) and try again.");
            throw new Exception("The update could not be installed, nothing was changed (" + e.Message + ").");
        }
    }

    static bool SameContent(string a, string b)
    {
        var fa = new FileInfo(a); var fb = new FileInfo(b);
        if (fa.Length != fb.Length) return false;
        using (var sa = fa.OpenRead())
        using (var sb = new FileStream(b, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
        {
            var ba = new byte[1 << 16]; var bb = new byte[1 << 16];
            while (true)
            {
                int na = sa.Read(ba, 0, ba.Length);
                if (na == 0) return true;
                int nb = 0; while (nb < na) { int r = sb.Read(bb, nb, na - nb); if (r <= 0) return false; nb += r; }
                for (int i = 0; i < na; i++) if (ba[i] != bb[i]) return false;
            }
        }
    }
}

// ------------------------------------------------------------------ disc check
static class Disc
{
    public const string Serial = "SLUS_206.69";

    // Reads the ISO 9660 root directory and SYSTEM.CNF. Returns null if it is the right game,
    // otherwise a short reason for the player.
    public static string Check(string path, out string volume)
    {
        volume = "";
        try
        {
            using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            {
                if (f.Length < 32 * 2048) return "This file is too small to be a PS2 disc image.";
                byte[] pvd = ReadSector(f, 16);
                if (pvd[0] != 1 || Encoding.ASCII.GetString(pvd, 1, 5) != "CD001")
                    return "Not a valid ISO image (no ISO 9660 volume found).";
                volume = Encoding.ASCII.GetString(pvd, 40, 32).Trim();
                int rootLba = BitConverter.ToInt32(pvd, 156 + 2);
                int rootLen = BitConverter.ToInt32(pvd, 156 + 10);
                byte[] cnf = ReadFile(f, rootLba, rootLen, "SYSTEM.CNF");
                if (cnf == null) return "This disc has no SYSTEM.CNF — it does not look like a PS2 game.";
                string text = Encoding.ASCII.GetString(cnf).ToUpperInvariant();
                if (text.IndexOf(Serial) < 0)
                {
                    string boot = "";
                    int i = text.IndexOf("BOOT2");
                    if (i >= 0) { int e = text.IndexOf('\n', i); boot = text.Substring(i, (e > i ? e : text.Length) - i).Trim(); }
                    return "Wrong game or region. Expected the USA release (SLUS-20669)" + (boot.Length > 0 ? ", found " + boot.Replace("BOOT2", "").Trim(' ', '=', '\r') : "") + ".";
                }
                return null;
            }
        }
        catch (Exception e) { return "Could not read the file: " + e.Message; }
    }

    static byte[] ReadSector(FileStream f, long lba)
    {
        byte[] b = new byte[2048];
        f.Seek(lba * 2048, SeekOrigin.Begin);
        int n = 0; while (n < 2048) { int r = f.Read(b, n, 2048 - n); if (r <= 0) break; n += r; }
        return b;
    }

    static byte[] ReadFile(FileStream f, int dirLba, int dirLen, string name)
    {
        int sectors = Math.Max(1, (dirLen + 2047) / 2048);
        for (int s = 0; s < sectors && s < 64; s++)
        {
            byte[] d = ReadSector(f, dirLba + s);
            int p = 0;
            while (p < 2048)
            {
                int len = d[p]; if (len == 0) break;
                int nameLen = d[p + 32];
                string n = Encoding.ASCII.GetString(d, p + 33, nameLen);
                int semi = n.IndexOf(';'); if (semi >= 0) n = n.Substring(0, semi);
                if (string.Equals(n, name, StringComparison.OrdinalIgnoreCase))
                {
                    int lba = BitConverter.ToInt32(d, p + 2), size = BitConverter.ToInt32(d, p + 10);
                    if (size <= 0 || size > 64 * 1024) return null;
                    byte[] data = new byte[size];
                    f.Seek((long)lba * 2048, SeekOrigin.Begin);
                    int got = 0; while (got < size) { int r = f.Read(data, got, size - got); if (r <= 0) break; got += r; }
                    return data;
                }
                p += len;
            }
        }
        return null;
    }
}

// ------------------------------------------------------------------ config\rda.ini (shared with the game)
static class Ini
{
    static string PathOf(string root) { return System.IO.Path.Combine(root, "config", "rda.ini"); }

    public static string Get(string root, string key)
    {
        try
        {
            foreach (string l in File.ReadAllLines(PathOf(root), Encoding.UTF8))
                if (l.StartsWith(key + "=")) return l.Substring(key.Length + 1).Trim();
        }
        catch { }
        return null;
    }

    // replaces (or adds) the given keys and keeps every other line as the game wrote it
    public static void Set(string root, Dictionary<string, string> values)
    {
        string p = PathOf(root);
        Directory.CreateDirectory(System.IO.Path.GetDirectoryName(p));
        var lines = new List<string>();
        try { lines.AddRange(File.ReadAllLines(p, Encoding.UTF8)); }
        catch (FileNotFoundException) { }
        var done = new HashSet<string>();
        for (int i = 0; i < lines.Count; i++)
            foreach (var kv in values)
                if (lines[i].StartsWith(kv.Key + "=")) { lines[i] = kv.Key + "=" + kv.Value; done.Add(kv.Key); }
        if (lines.Count == 0) lines.Add("; Resident Evil: Dead AIM by haaisexyz — settings (also changed in game with F1)");
        foreach (var kv in values) if (!done.Contains(kv.Key)) lines.Add(kv.Key + "=" + kv.Value);
        string temporary = p + "." + Guid.NewGuid().ToString("N") + ".tmp";
        byte[] bytes = Encoding.UTF8.GetBytes(string.Join("\r\n", lines.ToArray()) + "\r\n");
        bool staged = false;
        try
        {
            using (FileStream file = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                staged = true;
                file.Write(bytes, 0, bytes.Length);
                file.Flush(true);
            }
            if (File.Exists(p)) File.Replace(temporary, p, null);
            else File.Move(temporary, p);
            staged = false;
        }
        finally
        {
            if (staged) try { File.Delete(temporary); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
    }
}

// ------------------------------------------------------------------ the window
// A boarding pass for an ocean liner: aged paper on a wet night,
// typed fields for the disc image, a tear-off stub that boards the ship, and an ink stamp once the
// disc has been inspected.
class LauncherForm : Form
{
    const int W = 980, BaseH = 600, BannerH = 104;
    int H = BaseH;   // grows while the update banner is shown
#if TEST_OLD_VERSION
    const string Version = "alpha 1.0.3";   // only for testing the update flow
#else
    const string Version = "1.3.4";
#endif
    float k = 1f;

    // ticket geometry
    const float TX = 58, TY = 78, TW = 864, TH = 420, STUB = 236;
    static float SX { get { return TX + TW - STUB; } }   // perforation

    // paper and inks
    static readonly Color Night = Color.FromArgb(9, 11, 14);
    static readonly Color Paper = Color.FromArgb(229, 220, 200);
    static readonly Color InkBlack = Color.FromArgb(34, 36, 40);
    static readonly Color InkSoft = Color.FromArgb(92, 84, 70);
    static readonly Color Rule = Color.FromArgb(150, 136, 112);
    static readonly Color StampRed = Color.FromArgb(176, 34, 38);
    static readonly Color StampBlue = Color.FromArgb(38, 58, 140);
    static readonly Color Pale = Color.FromArgb(150, 156, 160);
    static readonly Color Dim = Color.FromArgb(86, 92, 98);

    readonly string root;
    string iso, problem, volume = "";
    volatile ReleaseUpdate update;
    Updater updater;                 // set while an update is downloading/installing
    volatile bool restarting;
    string updError;                 // last update failure, shown in the banner
    bool updLater;                   // banner folded into a footer link for this session
    float updAt = -10;               // when the banner appeared (slide-in)
    string updatedFrom;              // set by the previous launcher after an update
    bool Updating { get { return updater != null || restarting; } }

    // building the game on this computer (first start, and quick re-optimization after playing)
    volatile bool preparing; volatile int prepPct; volatile string prepStep = "", prepNote = "";
    string prepError; Process buildProc; bool closing;
    bool buildRequired, autoPrepared;
    class Pkg { public string Name, Url, Sha256; public long Size; public Pkg(string n, string u, long z, string h) { Name = n; Url = u; Size = z; Sha256 = h; } }
    static readonly Pkg Python = new Pkg("python-3.12.10-embed-amd64.zip", "https://www.python.org/ftp/python/3.12.10/python-3.12.10-embed-amd64.zip", 11133606, "4acbed6dd1c744b0376e3b1cf57ce906f9dc9e95e68824584c8099a63025a3c3");
    static readonly Pkg Rabbitizer = new Pkg("rabbitizer-1.16.2-cp34-abi3-win_amd64.whl", "https://files.pythonhosted.org/packages/25/fa/56eb68dbd6414590d0c0e843e3fd6eac1c1d9b6ad1b1f8a78e4d82b0cd0f/rabbitizer-1.16.2-cp34-abi3-win_amd64.whl", 125350, "3066c0484b9ea458a5b446ca41cf42b9ee9163f602a7796b699037f2aa9a8524");
    static readonly Pkg Elftools = new Pkg("pyelftools-0.33-py3-none-any.whl", "https://files.pythonhosted.org/packages/46/2a/f9697576603dae937727827505a6126a066affb227034e77e6f9068910da/pyelftools-0.33-py3-none-any.whl", 201178, "f215ad5f47d3f1373a21496a6c9e0707c622840d0622f23ff7ce08678b020036");
    static readonly Pkg MinGW = new Pkg("winlibs-x86_64-posix-seh-gcc-16.2.0-mingw-w64ucrt-14.0.0-r3.zip", "https://github.com/brechtsanders/winlibs_mingw/releases/download/16.2.0posix-23.1.3-14.0.0-ucrt-r3/winlibs-x86_64-posix-seh-gcc-16.2.0-mingw-w64ucrt-14.0.0-r3.zip", 276414382, "3c69305081e4a647144339a936244fcf7d3d9e558319e1ad7be2cd2886d4b6a1");
    bool checking, dragOver, fullscreen, wide, hdTextures, shoulderCamera, classicMode;
    bool dx12Output, outputSharpen;
    float stampAt = -10;           // time the current stamp landed (for the thump)
    string stampKey = "";
    Bitmap backdrop, ticket, stampBmp;

    readonly System.Windows.Forms.Timer tick = new System.Windows.Forms.Timer();
    readonly Stopwatch clock = Stopwatch.StartNew();
    readonly Random rnd = new Random(1998);
    float[] rx, ry, rl, rs;

    string hover = "";
    readonly Dictionary<string, RectangleF> hit = new Dictionary<string, RectangleF>();
    Point dragFrom; bool dragging;

    string Serif, Type, Label;

    public LauncherForm(string[] args)
    {
        if (args.Length == 2 && args[0] == "--updated") updatedFrom = args[1];
        root = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\');
        if (string.Equals(System.IO.Path.GetFileName(root), "bin", StringComparison.OrdinalIgnoreCase) ||
            string.Equals(System.IO.Path.GetFileName(root), "launcher", StringComparison.OrdinalIgnoreCase))
            root = System.IO.Path.GetDirectoryName(root);

        Text = "Resident Evil: Dead Aim";
        FormBorderStyle = FormBorderStyle.None;
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = Night;
        AllowDrop = true;
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        using (var g = CreateGraphics()) k = g.DpiX / 96f;
        ClientSize = new Size((int)(W * k), (int)(H * k));
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

        Serif = PickFont("Constantia", "Georgia", "Cambria", "Times New Roman");
        Type = PickFont("Courier New", "Consolas");
        Label = PickFont("Bahnschrift SemiCondensed", "Bahnschrift", "Segoe UI");

        fullscreen = Ini.Get(root, "tela_cheia") != "0";
        wide = Ini.Get(root, "widescreen") != "0";
        hdTextures = Ini.Get(root, "texturas_hd") != "0";
        shoulderCamera = Ini.Get(root, "camera_ombro") != "0";   // (on by default)
        classicMode = Ini.Get(root, "modo_classico") == "1";      // the game as on the PS2: its own menus, HUD, crosshair, cameras
        dx12Output = Ini.Get(root, "graphics_api") != "d3d11";
        outputSharpen = Ini.Get(root, "dx11_sharpen") == "1";
        string saved = Ini.Get(root, "disc");
        if (!string.IsNullOrEmpty(saved) && File.Exists(saved)) Verify(saved);
        else { string found = FindIso(root); if (found != null) Verify(found); }

        int n = 170;
        rx = new float[n]; ry = new float[n]; rl = new float[n]; rs = new float[n];
        for (int i = 0; i < n; i++) { rx[i] = (float)rnd.NextDouble() * (W + 200); ry[i] = (float)rnd.NextDouble() * H; rl[i] = 12 + (float)rnd.NextDouble() * 26; rs[i] = 0.5f + (float)rnd.NextDouble() * 0.7f; }

        tick.Interval = 33;
        tick.Tick += delegate { Invalidate(); };
        tick.Start();
    }

    protected override void OnShown(EventArgs e)
    {
        base.OnShown(e);
        ThreadPool.QueueUserWorkItem(delegate
        {
            Updater.Cleanup(root);
            var found = ReleaseUpdate.Check(Version);
            if (found == null || closing) return;
            try { BeginInvoke((MethodInvoker)delegate { ShowUpdate(found); }); }
            catch (InvalidOperationException) { }
        });
    }

    // ------------------------------------------------------------------ updates
    void ShowUpdate(ReleaseUpdate found)
    {
        update = found; updAt = Now; updLater = false;
        SetHeight(BaseH + BannerH);
    }

    void SetHeight(int h)
    {
        if (h == H) return;
        int dy = (int)((h - H) * k);
        H = h;
        if (backdrop != null) { backdrop.Dispose(); backdrop = null; }
        if (ticket != null) { ticket.Dispose(); ticket = null; }
        ClientSize = new Size((int)(W * k), (int)(H * k));
        if (WindowState == FormWindowState.Normal)
        {
            var area = Screen.FromControl(this).WorkingArea;
            Top = Math.Max(area.Top, Math.Min(Top - dy / 2, area.Bottom - Height));
        }
        Invalidate();
    }

    void StartUpdate()
    {
        var u = update;
        if (u == null || Updating) return;
        if (!u.CanInstall || Updater.IsDevFolder(root)) { OpenUrl(u.Url); return; }
        if (preparing || checking) return;
        updError = null;
        var up = new Updater(root, u, delegate { return closing; });
        updater = up;
        // not a background thread: closing the window never stops an installation half way
        var t = new Thread(delegate ()
        {
            try
            {
                up.Run();
                restarting = true;
                if (!closing) BeginInvoke((MethodInvoker)Restart);
            }
            catch (OperationCanceledException) { }
            catch (Exception e) { updError = e.Message; }
            finally { updater = null; }
        });
        t.Start();
    }

    void Restart()
    {
        string exe = System.IO.Path.Combine(root, Updater.LauncherName);
        try
        {
            Process.Start(new ProcessStartInfo(exe, "--updated \"" + Version + "\"") { WorkingDirectory = root, UseShellExecute = false });
            Close();
        }
        catch (Exception e)
        {
            restarting = false;
            updError = "The update is installed. Please open the launcher again (" + e.Message + ").";
        }
    }

    static string PickFont(params string[] names)
    {
        using (var fc = new InstalledFontCollection())
        {
            var have = new HashSet<string>();
            foreach (var f in fc.Families) have.Add(f.Name);
            foreach (var n in names) if (have.Contains(n)) return n;
        }
        return "Segoe UI";
    }

    static string FindIso(string dir)
    {
        try
        {
            foreach (var f in Directory.GetFiles(dir, "*.iso")) return f;
            foreach (var d in Directory.GetDirectories(dir))
                foreach (var f in Directory.GetFiles(d, "*.iso")) return f;
        }
        catch { }
        return null;
    }

    Font F(string family, float px, FontStyle st = FontStyle.Regular) { return new Font(family, px, st, GraphicsUnit.Pixel); }
    float Now { get { return (float)clock.Elapsed.TotalSeconds; } }

    // ------------------------------------------------------------------ disc
    void Verify(string path)
    {
        if (checking || preparing) return;
        iso = path; problem = null; checking = true; volume = "";
        var t = new Thread(delegate ()
        {
            string vol; string why = Disc.Check(path, out vol);
            Thread.Sleep(700);   // the inspector takes a moment
            BeginInvoke((MethodInvoker)delegate
            {
                checking = false; problem = why; volume = vol; stampAt = Now;
                if (why == null)
                {
                    Save();
                    prepError = null;
                    buildRequired = NeedsBuild();
                    if (updatedFrom != null && buildRequired && !autoPrepared) { autoPrepared = true; Prepare(); }
                    if (!buildRequired && File.Exists(GameExe)) StartMovies();   // already built: HD movies can start now
                }
            });
        });
        t.IsBackground = true; t.Start();
    }

    bool Ready { get { return iso != null && !checking && problem == null; } }
    bool CanBoard { get { return Ready && !preparing && prepError == null && !buildRequired && File.Exists(GameExe); } }
    string GameExe { get { return System.IO.Path.Combine(root, "bin", "rda_jogo.exe"); } }
    // build tools live in a short fixed folder shared by all versions (deep project folders would hit
    // the 260-character path limit while unpacking the compiler); delete it to remove them
    // (if the user's profile folder has non-ASCII letters, the compiler could not run from it: then the
    // tools go to ProgramData, or to the root of the system drive)
    static string Tools
    {
        get
        {
            string[] bases = { Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                               Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData),
                               System.IO.Path.GetPathRoot(Environment.SystemDirectory) };
            foreach (var b in bases)
            {
                if (string.IsNullOrEmpty(b)) continue;
                string p = System.IO.Path.Combine(b, "DeadAimPort", "tools");
                bool ascii = true; foreach (char ch in p) if (ch > 126) { ascii = false; break; }
                if (ascii) return p;
            }
            return System.IO.Path.Combine(bases[0], "DeadAimPort", "tools");
        }
    }

    // the game has to be (re)built: missing, built by another version, or new vector-unit programs
    // were collected while playing (they become native code, which is faster)
    string BuildIdentity()
    {
        var disc = new FileInfo(iso);
        return Version + "\n" + disc.FullName + "\n" + disc.Length + "\n" + disc.LastWriteTimeUtc.Ticks;
    }

    bool NeedsBuild()
    {
        if (!File.Exists(GameExe)) return true;
        string stamp = System.IO.Path.Combine(root, ".build", "built.txt");
        try { if (File.ReadAllText(stamp) != BuildIdentity()) return true; } catch { return true; }
        return NewPrograms() > 0;
    }
    int NewPrograms()
    {
        int n = 0;
        try
        {
            DateTime built = File.GetLastWriteTimeUtc(System.IO.Path.Combine(root, ".build", "built.txt"));
            foreach (var d in new[] { "vu1", "vu0" })
            {
                string dir = System.IO.Path.Combine(root, "disco", d);
                if (Directory.Exists(dir)) foreach (var f in Directory.GetFiles(dir, "*.bin")) if (File.GetLastWriteTimeUtc(f) > built) n++;
            }
        }
        catch { }
        return n;
    }

    void Prepare()
    {
        if (preparing || !Ready || Updating) return;
        preparing = true; prepError = null; prepPct = 0; prepStep = "Getting ready"; prepNote = "";
        var t = new Thread(PrepareThread); t.IsBackground = true; t.Start();
    }

    void PrepareThread()
    {
        FileStream buildLock = null;
        FileStream toolsLock = null;
        try
        {
            string buildDir = System.IO.Path.Combine(root, ".build");
            Directory.CreateDirectory(buildDir);
            buildLock = AcquireLock(buildDir, "launcher.lock");
            string identity = BuildIdentity();
            bool optimize = File.Exists(GameExe);
            string py = System.IO.Path.Combine(Tools, "python", "python.exe");
            string gccDir = System.IO.Path.Combine(Tools, "mingw64", "bin");
            Directory.CreateDirectory(Tools);
            bool needPy = !File.Exists(py) || !Directory.Exists(System.IO.Path.Combine(Tools, "python", "rabbitizer")) || !Directory.Exists(System.IO.Path.Combine(Tools, "python", "elftools"));
            bool needCc = !File.Exists(System.IO.Path.Combine(gccDir, "gcc.exe"));
            if (needPy || needCc)
            {
                toolsLock = AcquireLock(Tools, "bootstrap.lock");
                needPy = !File.Exists(py)
                    || !Directory.Exists(System.IO.Path.Combine(Tools, "python", "rabbitizer"))
                    || !Directory.Exists(System.IO.Path.Combine(Tools, "python", "elftools"));
                needCc = !File.Exists(System.IO.Path.Combine(gccDir, "gcc.exe"));
            }
            int buildFrom = needPy || needCc ? 55 : 0;   // share of the bar used by the downloads
            if (needPy || needCc)
                prepNote = "First start: tools download once (about 290 MB), then the game is built from your disc.";
            else if (optimize)
                prepNote = "Optimizing for the areas you have visited (about a minute).";
            else
                prepNote = "Building the game from your own disc (a few minutes).";
            // free space: the compiler needs ~1.1 GB while it is being unpacked, the build ~0.4 GB
            CheckSpace(Tools, (needCc ? 1200L : 0) + (needPy ? 60L : 0));
            CheckSpace(root, 450);

            if (needPy)
            {
                string tmp = System.IO.Path.Combine(Tools, "python.tmp"), dst = System.IO.Path.Combine(Tools, "python");
                if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
                if (Directory.Exists(dst)) Directory.Delete(dst, true);
                Directory.CreateDirectory(tmp);
                foreach (var pkg in new[] { Python, Rabbitizer, Elftools })
                {
                    string file = Download(pkg, 0, 4, "Downloading Python");
                    Unzip(file, tmp, null, 4, 5, "Unpacking Python");
                    File.Delete(file);
                }
                Directory.Move(tmp, dst);
            }
            if (needCc)
            {
                string tmp = System.IO.Path.Combine(Tools, "mingw.tmp"), dst = System.IO.Path.Combine(Tools, "mingw64");
                if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
                if (Directory.Exists(dst)) Directory.Delete(dst, true);
                string file = Download(MinGW, 5, 40, "Downloading the C compiler (MinGW-w64, GCC 16.2)");
                Unzip(file, tmp, "mingw64/share/", 40, 55, "Unpacking the C compiler");
                File.Delete(file);
                Directory.Move(System.IO.Path.Combine(tmp, "mingw64"), dst);
                Directory.Delete(tmp, true);
            }

            // build (incremental): tools\build.py reads the executable from the player's disc
            if (toolsLock != null) toolsLock.Dispose();
            toolsLock = null;
            prepPct = buildFrom; prepStep = "Building the game";
            var psi = new ProcessStartInfo(py, "-u \"" + System.IO.Path.Combine(root, "tools", "build.py") + "\" --iso \"" + iso + "\" --gcc-dir \"" + gccDir + "\"");
            psi.WorkingDirectory = root; psi.UseShellExecute = false; psi.CreateNoWindow = true;
            psi.RedirectStandardOutput = true; psi.RedirectStandardError = true;
            psi.StandardOutputEncoding = Encoding.UTF8;
            var log = new StringBuilder();
            using (var pr = Process.Start(psi))
            {
                buildProc = pr;
                pr.ErrorDataReceived += delegate (object o, DataReceivedEventArgs a) { if (a.Data != null) lock (log) log.AppendLine(a.Data); };
                pr.BeginErrorReadLine();
                string line;
                while ((line = pr.StandardOutput.ReadLine()) != null)
                {
                    lock (log) log.AppendLine(line);
                    if (line.StartsWith("PROGRESS "))
                    {
                        var parts = line.Split(new[] { ' ' }, 4);
                        int done, total;
                        if (parts.Length == 4 && int.TryParse(parts[1], out done) && int.TryParse(parts[2], out total) && total > 0)
                        { prepPct = buildFrom + (100 - buildFrom) * done / total; prepStep = parts[3]; }
                    }
                }
                pr.WaitForExit();
                buildProc = null;
                try { File.WriteAllText(System.IO.Path.Combine(root, ".build", "build.log"), log.ToString()); } catch { }
                if (closing) return;
                if (pr.ExitCode != 0)
                {
                    string last = "";
                    foreach (var l in log.ToString().Split('\n')) if (l.Trim().StartsWith("error")) last = l.Trim();
                    throw new Exception((last.Length > 0 ? last : "the build failed") + " (details in .build\\build.log)");
                }
            }
            if (BuildIdentity() != identity) throw new IOException("The disc image changed during preparation.");
            if (!File.Exists(GameExe)) throw new IOException("Preparation finished but bin\\rda_jogo.exe is missing.");
            File.WriteAllText(System.IO.Path.Combine(root, ".build", "built.txt"), identity);
            buildRequired = false;
            prepPct = 100; prepStep = "Ready";
            StartMovies();
        }
        catch (Exception e) { if (!closing) prepError = e.Message; }
        finally
        {
            if (toolsLock != null) toolsLock.Dispose();
            if (buildLock != null) buildLock.Dispose();
            preparing = false;
        }
    }

    internal static FileStream AcquireLock(string directory, string name)
    {
        try
        {
            return new FileStream(System.IO.Path.Combine(directory, name),
                                  FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
        }
        catch (IOException e)
        {
            throw new IOException("Could not lock the preparation folder. Close any other launcher and try again. " + e.Message, e);
        }
    }

    internal static void CheckSpace(string path, long needMb)
    {
        if (needMb <= 0) return;
        try
        {
            var d = new DriveInfo(System.IO.Path.GetPathRoot(System.IO.Path.GetFullPath(path)));
            long free = d.AvailableFreeSpace >> 20;
            if (free < needMb) throw new Exception("Not enough free space on drive " + d.Name + ": " + needMb + " MB needed, " + free + " MB free.");
        }
        catch (ArgumentException) { }
    }

    // download with progress and SHA-256 check (three attempts); returns the local file
    // HD movies: after the build, the 30 movies on the player's disc are upscaled 3x by AI (Real-ESRGAN, Vulkan)
    // into mods\movies, in the background and at low priority; tools\filmes_hd.py pauses while the game runs and
    // resumes where it stopped. Movies not yet converted play as on the disc. "filmes_hd=0" in rda.ini turns it off.
    static readonly Pkg Esrgan = new Pkg("realesrgan-ncnn-vulkan-20220424-windows.zip", "https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-windows.zip", 45474481, "abc02804e17982a3be33675e4d471e91ea374e65b70167abc09e31acb412802d");
    static readonly Pkg Ffmpeg = new Pkg("ffmpeg-7.1.1-essentials_build.zip", "https://github.com/GyanD/codexffmpeg/releases/download/7.1.1/ffmpeg-7.1.1-essentials_build.zip", 92234348, "04861d3339c5ebe38b56c19a15cf2c0cc97f5de4fa8910e4d47e5e6404e4a2d4");
    volatile string moviesNote; string moviesLog;
    string MoviesNote()
    {
        if (moviesLog == null || !File.Exists(moviesLog)) return moviesNote;
        try
        {
            string last = null;
            using (var fs = new FileStream(moviesLog, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            using (var r = new StreamReader(fs))
            { string l; while ((l = r.ReadLine()) != null) if (l.StartsWith("PROGRESS ") || l.StartsWith("ESPERA") || l.StartsWith("falhou")) last = l; }
            if (last == null) return moviesNote;
            if (last.StartsWith("ESPERA")) return "HD movies: paused while the game is open, they continue when you close it.";
            if (last.StartsWith("falhou")) return "HD movies could not be made on this PC (details in .build\\movies.log). Movies play as on the disc.";
            var p = last.Split(new[] { ' ' }, 4); long d, t;
            if (p.Length == 4 && long.TryParse(p[1], out d) && long.TryParse(p[2], out t) && t > 0)
                return d >= t ? null : "HD movies: upscaling your disc's movies by AI in the background (" + (100 * d / t) + "%). You can play meanwhile.";
        }
        catch { }
        return moviesNote;
    }

    int moviesStarted;
    void StartMovies()
    {
        if (Interlocked.Exchange(ref moviesStarted, 1) != 0) return;   // once per launcher session
        var mt = new Thread(MoviesThread); mt.IsBackground = true; mt.Start();
    }

    void MoviesThread()
    {
        try
        {
            string movies = System.IO.Path.Combine(root, "mods", "movies");
            if (File.Exists(System.IO.Path.Combine(movies, "pronto.txt"))) return;
            string ini = System.IO.Path.Combine(root, "config", "rda.ini");
            // AI movies are opt-in (filmes_hd=1): the result still looks like the disc (2003 CG at 640x352), not worth the download
            if (!File.Exists(ini) || !File.ReadAllText(ini).Contains("filmes_hd=1")) return;
            CheckSpace(root, 2500);   // ~1.2 GB of movies + frames of one movie at a time
            string es = System.IO.Path.Combine(Tools, "realesrgan"), ff = System.IO.Path.Combine(Tools, "ffmpeg");
            string esExe = System.IO.Path.Combine(es, "realesrgan-ncnn-vulkan.exe"), ffExe = System.IO.Path.Combine(ff, "bin", "ffmpeg.exe");
            if (!File.Exists(esExe))
            {
                moviesNote = "HD movies: downloading the AI upscaler (45 MB)...";
                string z = Download(Esrgan, 0, 0, "HD movies"), tmp = es + ".tmp";
                if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
                Unzip(z, tmp, null, 0, 0, "HD movies"); File.Delete(z);
                if (Directory.Exists(es)) Directory.Delete(es, true);
                Directory.Move(tmp, es);
            }
            if (!File.Exists(ffExe))
            {
                moviesNote = "HD movies: downloading the video tools (ffmpeg, 88 MB)...";
                string z = Download(Ffmpeg, 0, 0, "HD movies"), tmp = ff + ".tmp";
                if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
                Unzip(z, tmp, null, 0, 0, "HD movies"); File.Delete(z);
                if (Directory.Exists(ff)) Directory.Delete(ff, true);
                Directory.Move(System.IO.Path.Combine(tmp, "ffmpeg-7.1.1-essentials_build"), ff);
                Directory.Delete(tmp, true);
            }
            moviesNote = "HD movies: starting...";
            moviesLog = System.IO.Path.Combine(root, ".build", "movies.log");
            try { File.Delete(moviesLog); } catch { }
            string py = System.IO.Path.Combine(Tools, "python", "python.exe");
            var psi = new ProcessStartInfo(py, "-u \"" + System.IO.Path.Combine(root, "tools", "filmes_hd.py") + "\" --iso \"" + iso +
                "\" --esrgan \"" + es + "\" --ffmpeg \"" + ffExe + "\" --saida \"" + movies + "\" --log \"" + moviesLog + "\"");
            psi.WorkingDirectory = root; psi.UseShellExecute = false; psi.CreateNoWindow = true;
            var pr = Process.Start(psi);   // not waited for: it keeps going after the launcher closes
            try { pr.PriorityClass = ProcessPriorityClass.BelowNormal; } catch { }
        }
        catch (Exception e) { moviesNote = "HD movies were skipped: " + e.Message; }
    }

    string Download(Pkg pkg, int from, int to, string step)
    {
        for (int attempt = 1; ; attempt++)
        {
            try { return DownloadOnce(pkg, from, to, step); }
            catch (Exception e)
            {
                if (closing || attempt >= 3) throw new Exception("Could not download " + pkg.Name + " (" + e.Message + "). Check your internet connection and try again.");
                prepStep = "Connection problem, trying again (" + (attempt + 1) + " of 3)";
                Thread.Sleep(3000);
            }
        }
    }

    string DownloadOnce(Pkg pkg, int from, int to, string step)
    {
        string file = System.IO.Path.Combine(Tools, pkg.Name), part = file + ".part";
        prepStep = step;
        var req = (HttpWebRequest)WebRequest.Create(pkg.Url);
        req.UserAgent = "dead-aim-pc-port-launcher";
        req.AllowAutoRedirect = true;
        using (var resp = req.GetResponse())
        using (var src = resp.GetResponseStream())
        using (var dst = File.Create(part))
        using (var sha = SHA256.Create())
        {
            var buf = new byte[1 << 16]; long got = 0; int n;
            long total = resp.ContentLength > 0 ? resp.ContentLength : pkg.Size;
            while ((n = src.Read(buf, 0, buf.Length)) > 0)
            {
                if (closing) throw new Exception("cancelled");
                dst.Write(buf, 0, n); sha.TransformBlock(buf, 0, n, null, 0); got += n;
                prepPct = from + (int)((to - from) * Math.Min(1.0, (double)got / total));
                prepStep = step + "  ·  " + (got >> 20) + " of " + (total >> 20) + " MB";
            }
            sha.TransformFinalBlock(buf, 0, 0);
            string hex = BitConverter.ToString(sha.Hash).Replace("-", "").ToLowerInvariant();
            if (hex != pkg.Sha256) { dst.Close(); File.Delete(part); throw new Exception(pkg.Name + " did not pass the integrity check. Try again."); }
        }
        if (File.Exists(file)) File.Delete(file);
        File.Move(part, file);
        return file;
    }

    void Unzip(string zip, string dir, string skip, int from, int to, string step)
    {
        prepStep = step;
        string full = System.IO.Path.GetFullPath(dir) + System.IO.Path.DirectorySeparatorChar;
        using (var z = ZipFile.OpenRead(zip))
        {
            int i = 0, n = z.Entries.Count;
            foreach (var e in z.Entries)
            {
                i++;
                if (closing) throw new Exception("cancelled");
                if (skip != null && e.FullName.StartsWith(skip)) continue;
                if (e.FullName.Contains(".dist-info/")) continue;
                string dest = System.IO.Path.GetFullPath(System.IO.Path.Combine(dir, e.FullName));
                if (!dest.StartsWith(full)) continue;   // never outside the folder
                if (e.FullName.EndsWith("/")) { Directory.CreateDirectory(dest); continue; }
                Directory.CreateDirectory(System.IO.Path.GetDirectoryName(dest));
                e.ExtractToFile(dest, true);
                if (i % 200 == 0) prepPct = from + (to - from) * i / n;
            }
        }
        prepPct = to;
    }

    void Save()
    {
        var v = new Dictionary<string, string>();
        if (Ready) v["disc"] = iso;
        v["tela_cheia"] = fullscreen ? "1" : "0";
        v["widescreen"] = wide ? "1" : "0";
        v["texturas_hd"] = hdTextures ? "1" : "0";
        v["camera_ombro"] = shoulderCamera ? "1" : "0";
        v["modo_classico"] = classicMode ? "1" : "0";
        v["graphics_api"] = dx12Output ? "d3d12" : "d3d11";
        v["dx11_sharpen"] = outputSharpen ? "1" : "0";
        try { Ini.Set(root, v); } catch (Exception e) { problem = "Could not save settings: " + e.Message; }
    }

    void ChooseIso()
    {
        using (var d = new OpenFileDialog())
        {
            d.Title = "Select your own Resident Evil: Dead Aim (USA) disc image";
            d.Filter = "PS2 disc image (*.iso)|*.iso|All files (*.*)|*.*";
            if (iso != null) try { d.InitialDirectory = System.IO.Path.GetDirectoryName(iso); } catch { }
            if (d.ShowDialog(this) == DialogResult.OK) Verify(d.FileName);
        }
    }

    void SetupReShade()
    {
        if (checking || preparing || Updating) return;
        if (!File.Exists(GameExe))
        {
            MessageBox.Show(this, "Prepare the game first, then select ReShade again.", "ReShade");
            return;
        }
        using (var picker = new OpenFileDialog())
        {
            picker.Title = "Install ReShade for rda_jogo.exe (DirectX) — select the installer from reshade.me";
            picker.Filter = "ReShade Setup|ReShade_Setup*.exe";
            picker.RestoreDirectory = true;
            if (picker.ShowDialog(this) != DialogResult.OK) return;
            try
            {
                // Both renderers present via DXGI. OpenGL only renders off-screen.
                Process.Start(new ProcessStartInfo(picker.FileName, "\"" + GameExe + "\" --api dxgi")
                {
                    WorkingDirectory = System.IO.Path.GetDirectoryName(picker.FileName),
                    UseShellExecute = true
                });
            }
            catch (Exception e) { MessageBox.Show(this, e.Message, "Could not start ReShade Setup"); }
        }
    }

    void Launch()
    {
        string exe = System.IO.Path.Combine(root, "bin", "rda_jogo.exe");
        if (!File.Exists(exe)) { buildRequired = true; return; }
        Save();
        try
        {
            var psi = new ProcessStartInfo(exe);
            psi.WorkingDirectory = root;
            psi.UseShellExecute = false;
            psi.EnvironmentVariables["RDA_ISO"] = iso;
            Process.Start(psi);
            Close();
        }
        catch (Exception e) { prepError = "Could not start the game: " + e.Message; }
    }

    // ------------------------------------------------------------------ input
    protected override void OnMouseMove(MouseEventArgs e)
    {
        if (dragging) { Location = new Point(Location.X + e.X - dragFrom.X, Location.Y + e.Y - dragFrom.Y); return; }
        PointF p = new PointF(e.X / k, e.Y / k);
        string h = "";
        foreach (var kv in hit) if (kv.Value.Contains(p)) h = kv.Key;
        if (h != hover) { hover = h; Cursor = h.Length > 0 ? Cursors.Hand : Cursors.Default; }
    }
    protected override void OnMouseLeave(EventArgs e) { hover = ""; Cursor = Cursors.Default; }
    protected override void OnMouseDown(MouseEventArgs e)
    {
        if (e.Button == MouseButtons.Left && hover.Length == 0) { dragging = true; dragFrom = e.Location; }
    }
    protected override void OnMouseUp(MouseEventArgs e)
    {
        dragging = false;
        if (e.Button != MouseButtons.Left || hover.Length == 0) return;
        switch (hover)
        {
            case "close": Close(); break;
            case "min": WindowState = FormWindowState.Minimized; break;
            case "main": MainAction(); break;
            case "change": if (!checking && !preparing && !Updating) ChooseIso(); break;
            case "full": fullscreen = !fullscreen; Save(); break;
            case "wide": wide = !wide; Save(); break;
            case "hd": hdTextures = !hdTextures; Save(); break;
            case "shoulder": if (!classicMode) { shoulderCamera = !shoulderCamera; Save(); } break;
            case "classic": classicMode = !classicMode; Save(); break;
            case "dx12": dx12Output = true; Save(); break;
            case "dx11": dx12Output = false; Save(); break;
            case "reshade": SetupReShade(); break;
            case "outputsharp": outputSharpen = !outputSharpen; Save(); break;
            case "update": StartUpdate(); break;
            case "updnotes": if (update != null) OpenUrl(update.Url); break;
            case "updlater": updLater = true; SetHeight(BaseH); break;
            case "updshow": updLater = false; updAt = Now; SetHeight(BaseH + BannerH); break;
        }
    }

    void OpenUrl(string url)
    {
        try
        {
            Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });
        }
        catch (System.ComponentModel.Win32Exception)
        {
            MessageBox.Show(this, url, "Could not open the page", MessageBoxButtons.OK, MessageBoxIcon.Information);
        }
    }

    void MainAction()
    {
        if (checking || preparing || Updating) return;
        if (!Ready) { ChooseIso(); return; }
        bool prepareRequested = buildRequired || !File.Exists(GameExe);
        buildRequired = NeedsBuild();
        if (!buildRequired) Launch();
        else if (prepareRequested) Prepare();
    }
    protected override void OnKeyDown(KeyEventArgs e)
    {
        if (e.KeyCode == Keys.Escape) Close();
        if (e.KeyCode == Keys.Enter) MainAction();
    }
    protected override void OnDragEnter(DragEventArgs e)
    {
        if (!checking && !preparing && e.Data.GetDataPresent(DataFormats.FileDrop))
        { e.Effect = DragDropEffects.Copy; dragOver = true; }
    }
    protected override void OnDragLeave(EventArgs e) { dragOver = false; }
    protected override void OnDragDrop(DragEventArgs e)
    {
        dragOver = false;
        var files = e.Data.GetData(DataFormats.FileDrop) as string[];
        if (files != null && files.Length > 0) Verify(files[0]);
    }

    // ------------------------------------------------------------------ static artwork (drawn once)
    void Build()
    {
        int pw = (int)(W * k), ph = (int)(H * k);
        backdrop = new Bitmap(pw, ph);
        using (var g = Graphics.FromImage(backdrop))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.ScaleTransform(k, k);
            g.Clear(Night);
            // a single cold lamp above the counter
            Glow(g, W * 0.42f, -60, 520, Color.FromArgb(46, 150, 170, 185));
            // wet floor sheen at the bottom
            using (var b = new LinearGradientBrush(new RectangleF(0, H - 120, W, 120), Color.FromArgb(0, 30, 40, 48), Color.FromArgb(60, 30, 40, 48), 90f))
                g.FillRectangle(b, 0, H - 120, W, 120);
            // shadow under the ticket
            for (int i = 10; i >= 1; i--)
                using (var b = new SolidBrush(Color.FromArgb(10, 0, 0, 0)))
                    g.FillRectangle(b, TX - i + 6, TY - i + 12, TW + i * 2, TH + i * 2);
        }

        ticket = new Bitmap((int)(TW * k), (int)(TH * k));
        using (var g = Graphics.FromImage(ticket))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.ScaleTransform(k, k);
            g.Clear(Paper);
            // fibre and grain
            var r = new Random(20669);
            for (int i = 0; i < 9000; i++)
            {
                int a = r.Next(4, 18), v = r.Next(2) == 0 ? 255 : 60;
                using (var b = new SolidBrush(Color.FromArgb(a, v, v - (v > 100 ? 10 : 0), v - (v > 100 ? 30 : 0))))
                    g.FillRectangle(b, (float)r.NextDouble() * TW, (float)r.NextDouble() * TH, 1.2f, 1.2f);
            }
            for (int i = 0; i < 160; i++)
            {
                float fx = (float)r.NextDouble() * TW, fy = (float)r.NextDouble() * TH, len = 4 + (float)r.NextDouble() * 12, ang = (float)(r.NextDouble() * Math.PI);
                using (var p = new Pen(Color.FromArgb(22, 120, 100, 70), 0.6f))
                    g.DrawLine(p, fx, fy, fx + (float)Math.Cos(ang) * len, fy + (float)Math.Sin(ang) * len);
            }
            // age: a water stain, foxing spots and darker edges
            Glow(g, 150, 330, 120, Color.FromArgb(26, 140, 110, 60));
            using (var p = new Pen(Color.FromArgb(30, 120, 90, 50), 1.4f)) g.DrawEllipse(p, 52, 236, 190, 176);
            for (int i = 0; i < 26; i++) Glow(g, (float)r.NextDouble() * TW, (float)r.NextDouble() * TH, 2 + (float)r.NextDouble() * 5, Color.FromArgb(40, 130, 90, 40));
            using (var path = new GraphicsPath())
            {
                path.AddRectangle(new RectangleF(-30, -30, TW + 60, TH + 60));
                using (var pb = new PathGradientBrush(path))
                {
                    pb.CenterColor = Color.FromArgb(0, 0, 0, 0);
                    pb.SurroundColors = new[] { Color.FromArgb(110, 90, 66, 36) };
                    var bl = new Blend(3); bl.Factors = new[] { 0f, 0.15f, 1f }; bl.Positions = new[] { 0f, 0.12f, 1f };
                    pb.Blend = bl;
                    g.FillRectangle(pb, 0, 0, TW, TH);
                }
            }

            float sx = TW - STUB;
            // stub tint and perforation
            using (var b = new SolidBrush(Color.FromArgb(16, 120, 90, 40))) g.FillRectangle(b, sx, 0, STUB, TH);
            using (var b = new SolidBrush(Night))
            {
                g.FillEllipse(b, sx - 11, -11, 22, 22);
                g.FillEllipse(b, sx - 11, TH - 11, 22, 22);
                for (float y = 18; y < TH - 14; y += 9) g.FillEllipse(b, sx - 1.6f, y, 3.2f, 3.2f);
            }

            // header: engraved liner, line name, rules
            DrawEngraving(g, 30, 30);
            using (var f = F(Serif, 34)) using (var b = new SolidBrush(InkBlack)) Spaced(g, "BOARDING PASS", f, b, 158, 22, 6);
            using (var f = F(Label, 12)) using (var b = new SolidBrush(InkSoft)) Spaced(g, "TRANS-PACIFIC LINE   ·   FIRST CLASS   ·   DECK B", f, b, 160, 66, 2.2f);
            using (var f = F(Serif, 15, FontStyle.Italic)) using (var b = new SolidBrush(StampRed)) g.DrawString("Nº 20669", f, b, sx - 104, 28);
            using (var p = new Pen(Rule, 1f)) { g.DrawLine(p, 30, 96, sx - 26, 96); g.DrawLine(p, 30, 99, sx - 26, 99); }

            // field labels (values are typed live)
            string[] labels = { "DISC IMAGE", "SERIAL", "VOLUME", "PORT" };
            for (int i = 0; i < labels.Length; i++)
            {
                float y = 116 + i * 48;
                using (var f = F(Label, 11)) using (var b = new SolidBrush(InkSoft)) Spaced(g, labels[i], f, b, 30, y, 1.8f);
                using (var p = new Pen(Color.FromArgb(120, Rule), 1f)) { p.DashPattern = new[] { 1f, 3f }; g.DrawLine(p, 30, y + 38, sx - 26, y + 38); }
            }
            using (var f = F(Label, 11)) using (var b = new SolidBrush(InkSoft)) Spaced(g, "VOYAGE PREFERENCES", f, b, 30, 314, 1.8f);

            // stub furniture
            using (var f = F(Label, 11)) using (var b = new SolidBrush(InkSoft)) Spaced(g, "BOARDING", f, b, sx + 26, 28, 3f);
            using (var f = F(Serif, 13, FontStyle.Italic)) using (var b = new SolidBrush(InkSoft)) g.DrawString("admit one", f, b, sx + 26, 44);
            using (var p = new Pen(Rule, 1f)) g.DrawLine(p, sx + 26, 70, TW - 26, 70);
            Barcode(g, sx + 26, TH - 78, STUB - 52, 34);
            using (var f = F(Label, 10)) using (var b = new SolidBrush(InkSoft)) Spaced(g, "SLUS-20669  ·  DECK B", f, b, sx + 26, TH - 38, 1.6f);
        }
    }

    // the liner as a small ink engraving in the corner of the pass
    void DrawEngraving(Graphics g, float x, float y)
    {
        var st = g.Save();
        g.TranslateTransform(x, y); g.ScaleTransform(0.31f, 0.31f);
        float len = 360, by = 150;
        using (var p = new Pen(InkBlack, 2.6f))
        using (var thin = new Pen(Color.FromArgb(160, InkBlack), 1.6f))
        {
            var hull = new[] { new PointF(0, by - 20), new PointF(len - 22, by - 22), new PointF(len + 16, by - 33), new PointF(len, by - 4), new PointF(12, by), new PointF(-4, by - 14), new PointF(0, by - 20) };
            g.DrawLines(p, hull);
            g.DrawRectangle(p, 26, by - 34, len - 70, 13); g.DrawRectangle(p, 46, by - 45, len - 118, 11); g.DrawRectangle(p, 78, by - 55, len - 190, 10);
            g.DrawPolygon(p, new[] { new PointF(150, by - 55), new PointF(158, by - 82), new PointF(184, by - 82), new PointF(190, by - 55) });
            g.DrawLine(p, len - 60, by - 55, len - 58, by - 100); g.DrawLine(p, 62, by - 45, 64, by - 74);
            for (float hx = 0; hx < len; hx += 7) g.DrawLine(thin, hx + 4, by - 18, hx + 8, by - 6);   // hatching
            for (float wx = 32; wx < len - 50; wx += 10) g.DrawLine(thin, wx, by - 28, wx + 3, by - 28);
            for (int i = 0; i < 4; i++) g.DrawArc(thin, -30 + i * 22, 150 + i * 6, 60 + i * 120, 20, 200, 140);   // sea
        }
        g.Restore(st);
    }

    static void Barcode(Graphics g, float x, float y, float w, float h)
    {
        var r = new Random(20669); float cx = x;
        using (var b = new SolidBrush(Color.FromArgb(220, InkBlack)))
            while (cx < x + w - 3)
            {
                float bw = r.Next(1, 4) * 1.1f;
                if (r.Next(3) > 0) g.FillRectangle(b, cx, y, bw, h);
                cx += bw + r.Next(1, 3) * 1.1f;
            }
    }

    static void Glow(Graphics g, float cx, float cy, float r, Color c)
    {
        using (var path = new GraphicsPath())
        {
            path.AddEllipse(cx - r, cy - r, r * 2, r * 2);
            using (var pb = new PathGradientBrush(path)) { pb.CenterColor = c; pb.SurroundColors = new[] { Color.FromArgb(0, c) }; g.FillPath(pb, path); }
        }
    }

    // ink stamp: double frame, two lines of text, uneven ink (cached per message)
    Bitmap MakeStamp(string top, string bottom, Color ink)
    {
        int sw = (int)(300 * k), sh = (int)(104 * k);
        var bmp = new Bitmap(sw, sh);
        using (var g = Graphics.FromImage(bmp))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAlias;
            g.ScaleTransform(k, k);
            using (var p = new Pen(ink, 4f)) g.DrawRectangle(p, 4, 4, 292, 96);
            using (var p = new Pen(ink, 1.5f)) g.DrawRectangle(p, 11, 11, 278, 82);
            using (var b = new SolidBrush(ink))
            {
                using (var f = F(Label, 34, FontStyle.Bold)) { float tw = SpacedWidth(g, top, f, 3); Spaced(g, top, f, b, (300 - tw) / 2, 16, 3); }
                using (var f = F(Label, 15, FontStyle.Bold)) { float tw = SpacedWidth(g, bottom, f, 4); Spaced(g, bottom, f, b, (300 - tw) / 2, 62, 4); }
            }
        }
        // uneven ink: thin it out with noise, heavier towards one corner
        var r = new Random(top.GetHashCode());
        var data = bmp.LockBits(new Rectangle(0, 0, sw, sh), System.Drawing.Imaging.ImageLockMode.ReadWrite, System.Drawing.Imaging.PixelFormat.Format32bppArgb);
        var px = new byte[data.Stride * sh];
        Marshal.Copy(data.Scan0, px, 0, px.Length);
        for (int yy = 0; yy < sh; yy++)
            for (int xx = 0; xx < sw; xx++)
            {
                int o = yy * data.Stride + xx * 4;
                if (px[o + 3] == 0) continue;
                double press = 0.55 + 0.45 * ((double)xx / sw * 0.6 + (1 - (double)yy / sh) * 0.4);
                double n = r.NextDouble();
                double a = px[o + 3] * Math.Min(1.0, press * (n < 0.10 ? 0.15 : 0.75 + n * 0.35));
                px[o + 3] = (byte)Math.Max(0, Math.Min(255, a));
            }
        Marshal.Copy(px, 0, data.Scan0, px.Length);
        bmp.UnlockBits(data);
        return bmp;
    }

    // ------------------------------------------------------------------ painting
    protected override void OnPaint(PaintEventArgs e)
    {
        if (backdrop == null) Build();
        var g = e.Graphics;
        float t = Now;
        hit.Clear();
        g.DrawImageUnscaled(backdrop, 0, 0);
        g.ScaleTransform(k, k);
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;

        Rain(g, t, false);
        g.DrawImage(ticket, new RectangleF(TX, TY, TW, TH));
        DrawFields(g, t);
        DrawStub(g, t);
        DrawStamp(g, t);
        DrawStatus(g);
        DrawUpdateBanner(g, t);
        Rain(g, t, true);   // a few drops in front, landing on the pass
        DrawChrome(g);
        if (dragOver) DrawDropZone(g, t);
    }

    void Rain(Graphics g, float t, bool front)
    {
        int from = front ? 0 : 30, to = front ? 30 : rx.Length;
        float dt = 1f / 30f;
        using (var p = new Pen(Color.White, 1f))
            for (int i = from; i < to; i++)
            {
                ry[i] += 820 * rs[i] * dt; rx[i] -= 160 * rs[i] * dt;
                if (ry[i] > H + 30 || rx[i] < -40) { ry[i] = -30 - (float)rnd.NextDouble() * 80; rx[i] = (float)rnd.NextDouble() * (W + 220); }
                p.Color = Color.FromArgb(front ? 34 : (int)(22 + 28 * rs[i]), 175, 190, 200);
                g.DrawLine(p, rx[i], ry[i], rx[i] + rl[i] * 0.2f, ry[i] - rl[i]);
            }
    }

    // typed values: appear letter by letter after each inspection, like a typewriter
    string Typed(string s, float delay)
    {
        float since = Now - stampAt - delay;
        if (stampAt < 0 || since >= s.Length * 0.018f) return s;
        if (since <= 0) return "";
        return s.Substring(0, Math.Min(s.Length, (int)(since / 0.018f)));
    }

    void DrawFields(Graphics g, float t)
    {
        float x = TX + 30, sx = SX;
        string disc = checking ? "inspecting…" : iso == null ? "— not presented —" : System.IO.Path.GetFileName(iso);
        string serial = Ready ? "SLUS-20669   (USA)" : "—";
        string vol = Ready && volume.Length > 0 ? volume : "—";
        string port = "Native PC port  ·  haaisexyz";
        string[] vals = { Short(disc, 46), serial, vol, port };
        for (int i = 0; i < vals.Length; i++)
        {
            float y = TY + 116 + i * 48 + 13;
            bool empty = vals[i] == "—" || vals[i].StartsWith("— ");
            using (var f = F(Serif, 20))
            using (var b = new SolidBrush(empty ? Color.FromArgb(120, InkSoft) : Color.FromArgb(230, InkBlack)))
                g.DrawString(i == 3 ? vals[i] : Typed(vals[i], i * 0.12f), f, b, x - 1, y);
        }
        // "select your own ISO" next to the disc line
        if (!checking && !preparing && !Updating)
            TextLink(g, "change", iso == null ? "Select your ISO" : "Change ISO", sx - 26, TY + 114, true);

        // preferences: a three-column grid, renderer on its own row
        float py = TY + 336, cw = 196;
        Check(g, "full", "Borderless fullscreen", fullscreen, x, py);
        Check(g, "wide", "Widescreen 16:9", wide, x + cw, py);
        Check(g, "hd", "HD textures", hdTextures, x + cw * 2, py);
        Check(g, "shoulder", "Shoulder camera", shoulderCamera && !classicMode, x, py + 24);
        Check(g, "classic", "Classic mode (PS2)", classicMode, x + cw * 2, py + 24);
        Check(g, "outputsharp", "Output sharpening", outputSharpen, x + cw, py + 24);
        using (var f = F(Label, 11)) using (var b = new SolidBrush(InkSoft)) Spaced(g, "RENDERER", f, b, x, py + 51, 1.8f);
        if (!checking && !preparing && !Updating)
            TextLink(g, "reshade", "ReShade", x + 104, py + 48, false);
        Radio(g, "dx12", "Direct3D 12", dx12Output, x + cw, py + 48);
        Radio(g, "dx11", "Direct3D 11", !dx12Output, x + cw * 2, py + 48);
    }

    // one line under the pass: what the inspector found, what preparation is doing, or a hint
    void DrawStatus(Graphics g)
    {
        string s = null; Color c = Pale;
        if (!checking && iso != null && problem != null) { s = "Inspector: " + problem; c = Color.FromArgb(230, 120, 110); }
        else if (Ready && preparing) s = (updatedFrom != null ? "Updated to " + Version + ". " : "") + prepNote;
        else if (updatedFrom != null && CanBoard) { s = "Updated from " + updatedFrom + " to " + Version + ". Ready to board."; c = Color.FromArgb(150, 210, 150); }
        else if (iso == null && !checking) s = "Select your own disc image, or drop the .iso file on the pass.";
        else if (CanBoard && hover == "classic") s = "Classic mode: the original menus, HUD, crosshair, cameras and aiming, as on the PS2.";
        else if (CanBoard && classicMode) s = "Classic mode is on: the game's original menus, HUD and cameras. Press F1 in game for options.";
        else if (CanBoard && MoviesNote() != null) s = MoviesNote();
        else if (CanBoard) s = "Settings are saved automatically. Press F1 in game for the full options menu.";
        else if (Ready && prepError == null) s = "Preparation builds from your disc and may download up to 290 MB of build tools.";
        if (string.IsNullOrEmpty(s)) return;
        using (var f = F(Label, 12.5f)) using (var b = new SolidBrush(c))
            g.DrawString(s, f, b, new RectangleF(TX, TY + TH + 12, TW, 20));
    }

    void DrawStub(Graphics g, float t)
    {
        var r = new RectangleF(SX + 6, TY + 74, STUB - 12, TH - 160);
        bool hot = hover == "main";
        if (!checking && !preparing && !Updating) hit["main"] = r;
        if (hot) using (var b = new SolidBrush(Color.FromArgb(26, 90, 60, 20))) g.FillRectangle(b, r);
        float cx = SX + STUB / 2;
        var c = new StringFormat { Alignment = StringAlignment.Center };
        if (Ready && preparing)
        {
            int pct = prepPct;
            using (var f = F(Serif, 26)) using (var b = new SolidBrush(InkBlack)) g.DrawString("Preparing", f, b, cx, TY + 92, c);
            using (var f = F(Serif, 44)) using (var b = new SolidBrush(InkBlack)) g.DrawString(pct + "%", f, b, cx, TY + 124, c);
            float bx = SX + 30, bw = STUB - 60, by = TY + 190;
            using (var p = new Pen(Color.FromArgb(150, InkSoft), 1f)) g.DrawRectangle(p, bx, by, bw, 8);
            using (var b = new SolidBrush(InkBlack)) g.FillRectangle(b, bx + 2, by + 2, (bw - 4) * pct / 100f, 4);
            using (var f = F(Label, 10.5f)) using (var b = new SolidBrush(InkSoft))
                g.DrawString(prepStep, f, b, new RectangleF(SX + 18, by + 16, STUB - 36, 46), c);
        }
        else if (Ready && prepError != null)
        {
            using (var f = F(Serif, 30)) using (var b = new SolidBrush(InkBlack)) g.DrawString("Try\nagain", f, b, cx, TY + 100, c);
            using (var f = F(Label, 11)) using (var b = new SolidBrush(hot ? StampRed : InkSoft)) g.DrawString("CLICK TO RETRY", f, b, cx, TY + 196, c);
            using (var f = F(Type, 10.5f, FontStyle.Bold)) using (var b = new SolidBrush(StampRed))
                g.DrawString(prepError, f, b, new RectangleF(SX + 18, TY + 218, STUB - 36, 116), c);
        }
        else if (Ready && !CanBoard)
        {
            using (var f = F(Serif, 30)) using (var b = new SolidBrush(InkBlack)) g.DrawString("Prepare\nthe game", f, b, cx, TY + 100, c);
            using (var f = F(Label, 11)) using (var b = new SolidBrush(hot ? StampRed : InkSoft)) g.DrawString("CLICK TO BUILD FROM YOUR DISC", f, b, cx, TY + 212, c);
        }
        else if (Ready)
        {
            using (var f = F(Serif, 52)) using (var b = new SolidBrush(InkBlack)) g.DrawString("Board", f, b, cx, TY + 104, c);
            float ax = cx - 34 + (hot ? 8 : 0), ay = TY + 196;
            using (var p = new Pen(InkBlack, 2f)) { g.DrawLine(p, ax, ay, ax + 64, ay); g.DrawLine(p, ax + 52, ay - 8, ax + 64, ay); g.DrawLine(p, ax + 52, ay + 8, ax + 64, ay); }
            using (var f = F(Label, 11)) using (var b = new SolidBrush(InkSoft)) g.DrawString("START GAME  ·  ENTER", f, b, cx, TY + 222, c);
        }
        else if (checking)
        {
            using (var f = F(Serif, 22, FontStyle.Italic)) using (var b = new SolidBrush(InkSoft))
                g.DrawString("One moment,\nyour document\nis being checked" + new string('.', 1 + (int)(t * 3) % 3), f, b, cx, TY + 110, c);
        }
        else
        {
            using (var f = F(Serif, 30)) using (var b = new SolidBrush(InkBlack)) g.DrawString("Present\nyour disc", f, b, cx, TY + 100, c);
            using (var f = F(Label, 11)) using (var b = new SolidBrush(hot ? StampRed : InkSoft)) g.DrawString("CLICK TO SELECT YOUR OWN ISO", f, b, cx, TY + 212, c);
        }
    }

    void DrawStamp(Graphics g, float t)
    {
        if (checking || iso == null) return;
        string key = Ready ? "ok" : "no";
        if (key != stampKey || stampBmp == null)
        {
            if (stampBmp != null) stampBmp.Dispose();
            stampBmp = Ready ? MakeStamp("CLEARED", "FOR BOARDING", StampBlue) : MakeStamp("REFUSED", "DOCUMENT NOT ACCEPTED", StampRed);
            stampKey = key;
        }
        float since = t - stampAt, s = since < 0.16f ? 1.35f - 0.35f * (since / 0.16f) : 1f;
        float alpha = since < 0.16f ? since / 0.16f : 1f;
        var st = g.Save();
        g.TranslateTransform(TX + 470, TY + 246);
        g.RotateTransform(Ready ? -9f : 7f);
        g.ScaleTransform(s * 0.74f, s * 0.74f);
        var cm = new System.Drawing.Imaging.ColorMatrix(); cm.Matrix33 = 0.86f * alpha;
        using (var ia = new System.Drawing.Imaging.ImageAttributes())
        {
            ia.SetColorMatrix(cm);
            g.DrawImage(stampBmp, new Rectangle(-150, -52, 300, 104), 0, 0, stampBmp.Width, stampBmp.Height, GraphicsUnit.Pixel, ia);
        }
        g.Restore(st);
    }

    void TextLink(Graphics g, string id, string text, float right, float y, bool alignRight)
    {
        using (var f = F(Label, 13))
        {
            var sz = g.MeasureString(text, f);
            float x = alignRight ? right - sz.Width : right;
            var r = new RectangleF(x, y - 2, sz.Width, sz.Height + 4);
            if (!checking) hit[id] = r;
            bool hot = hover == id;
            using (var b = new SolidBrush(hot ? StampRed : InkSoft)) g.DrawString(text, f, b, x, y);
            using (var p = new Pen(hot ? StampRed : Color.FromArgb(140, InkSoft), 1f)) g.DrawLine(p, x + 3, y + sz.Height - 2, x + sz.Width - 3, y + sz.Height - 2);
        }
    }

    void Check(Graphics g, string id, string text, bool on, float x, float y)
    {
        using (var f = F(Label, 14.5f))
        {
            var sz = g.MeasureString(text, f);
            hit[id] = new RectangleF(x - 2, y - 2, sz.Width + 26, 22);
            bool hot = hover == id;
            using (var p = new Pen(hot ? StampRed : Color.FromArgb(200, InkBlack), 1.2f)) g.DrawRectangle(p, x, y + 3, 12, 12);
            if (on)
                using (var p = new Pen(StampRed, 2f)) { p.StartCap = p.EndCap = LineCap.Round; g.DrawLine(p, x + 2.5f, y + 9, x + 5.5f, y + 12.5f); g.DrawLine(p, x + 5.5f, y + 12.5f, x + 10.5f, y + 5); }
            using (var b = new SolidBrush(hot ? StampRed : on ? InkBlack : InkSoft)) g.DrawString(text, f, b, x + 19, y);
        }
    }

    void Radio(Graphics g, string id, string text, bool on, float x, float y)
    {
        using (var f = F(Label, 14.5f))
        {
            var sz = g.MeasureString(text, f);
            hit[id] = new RectangleF(x - 2, y - 2, sz.Width + 26, 22);
            bool hot = hover == id;
            using (var p = new Pen(hot ? StampRed : Color.FromArgb(200, InkBlack), 1.2f)) g.DrawEllipse(p, x, y + 3, 12, 12);
            if (on) using (var b = new SolidBrush(StampRed)) g.FillEllipse(b, x + 3, y + 6, 6, 6);
            using (var b = new SolidBrush(hot ? StampRed : on ? InkBlack : InkSoft)) g.DrawString(text, f, b, x + 19, y);
        }
    }

    void DrawChrome(Graphics g)
    {
        using (var f = F(Label, 12))
        using (var b = new SolidBrush(Pale))
            Spaced(g, Text, f, b, TX, 34, 3.4f);

        var rc = new RectangleF(W - 50, 22, 32, 28); hit["close"] = rc;
        var rm = new RectangleF(W - 86, 22, 32, 28); hit["min"] = rm;
        using (var p = new Pen(hover == "close" ? Color.FromArgb(240, 120, 110) : Pale, 1.3f))
        { float cx = rc.X + 16, cy = rc.Y + 14; g.DrawLine(p, cx - 5, cy - 5, cx + 5, cy + 5); g.DrawLine(p, cx + 5, cy - 5, cx - 5, cy + 5); }
        using (var p = new Pen(hover == "min" ? Color.White : Pale, 1.3f)) g.DrawLine(p, rm.X + 11, rm.Y + 15, rm.X + 21, rm.Y + 15);

        using (var f = F(Label, 11.5f))
        {
            using (var b = new SolidBrush(Dim))
                g.DrawString("Fan-made native port. Not affiliated with or endorsed by Capcom. Resident Evil is a trademark of Capcom. The game is not included.", f, b, TX, H - 52);
            var sz = g.MeasureString("haaisexyz", f);
            using (var b = new SolidBrush(Pale)) g.DrawString("haaisexyz", f, b, TX + TW - sz.Width, H - 52);
            var vz = g.MeasureString(Version, f);
            using (var b = new SolidBrush(Dim)) g.DrawString(Version, f, b, TX + TW - vz.Width, H - 32);
        }

        var available = update;
        if (available != null && updLater)
        {
            using (var f = F(Label, 14f, FontStyle.Underline))
            using (var b = new SolidBrush(hover == "updshow" ? Color.White : Color.FromArgb(240, 190, 110)))
            {
                string text = "Update available: " + available.Pretty + "  •  Show";
                float y = H - 33;
                var size = g.MeasureString(text, f);
                hit["updshow"] = new RectangleF(TX, y - 2, size.Width, size.Height + 4);
                g.DrawString(text, f, b, TX, y);
            }
        }
    }

    // the update banner under the pass: what is new, and one button that installs it
    void DrawUpdateBanner(Graphics g, float t)
    {
        var u = update;
        if (u == null || updLater) return;
        float a = Math.Min(1f, Math.Max(0f, (t - updAt) / 0.45f)), ease = 1 - (1 - a) * (1 - a);
        float x = TX, w = TW, h = BannerH - 10, y = TY + TH + 38 + (1 - ease) * 22;
        Func<int, int> A = delegate (int v) { return (int)(v * ease); };
        var up = updater;
        bool busy = up != null || restarting;
        float pulse = 0.5f + 0.5f * (float)Math.Sin(t * 3.4);

        // card: dark teak with a red ribbon, pulsing frame
        using (var b = new SolidBrush(Color.FromArgb(A(246), 24, 20, 17))) g.FillRectangle(b, x, y, w, h);
        Glow(g, x + 120, y + h / 2, 160, Color.FromArgb(A(busy ? 30 : (int)(22 + 20 * pulse)), 210, 60, 50));
        using (var b = new SolidBrush(Color.FromArgb(A(255), StampRed))) g.FillRectangle(b, x, y, 6, h);
        using (var p = new Pen(Color.FromArgb(A(busy ? 200 : (int)(130 + 120 * pulse)), 214, 72, 60), 1.6f)) g.DrawRectangle(p, x, y, w, h);

        float lx = x + 26, bx = x + w - 252, bw = 228, by = y + 16, bh = h - 32;
        using (var f = F(Label, 11.5f, FontStyle.Bold)) using (var b = new SolidBrush(Color.FromArgb(A(255), 236, 178, 96)))
            Spaced(g, busy ? "UPDATING THE PORT" : "NEW VERSION AVAILABLE  ·  " + u.Pretty.ToUpperInvariant(), f, b, lx, y + 12, 2.4f);

        var one = new StringFormat(StringFormatFlags.NoWrap) { Trimming = StringTrimming.EllipsisCharacter };
        using (var f = F(Serif, 25)) using (var b = new SolidBrush(Color.FromArgb(A(255), Paper)))
            g.DrawString(u.Headline, f, b, new RectangleF(lx, y + 28, bx - lx - 20, 34), one);

        // second part: notes, progress or the error
        string text; Color tc = Pale;
        if (up != null) text = up.Step;
        else if (restarting) text = "Installed. Opening the new launcher…";
        else if (updError != null) { text = updError; tc = Color.FromArgb(240, 130, 115); }
        else if (preparing) text = "The update can be installed when preparation has finished.";
        else text = u.Summary.Length > 0 ? u.Summary : "A newer version of the port is ready.";
        var two = new StringFormat { Trimming = StringTrimming.EllipsisWord };
        using (var f = F(Label, 12.5f)) using (var b = new SolidBrush(Color.FromArgb(A(255), tc)))
            g.DrawString(text, f, b, new RectangleF(lx, y + 60, bx - lx - 20, 32), two);

        // small links on the label row
        if (!busy)
        {
            float rx = bx - 22;
            rx = BannerLink(g, "updlater", "Later", rx, y + 11, A(255));
            BannerLink(g, "updnotes", "What's new", rx - 18, y + 11, A(255));
        }

        // the button
        var r = new RectangleF(bx, by, bw, bh);
        var c = new StringFormat { Alignment = StringAlignment.Center };
        if (busy)
        {
            int pct = up != null ? up.Pct : 100;
            using (var p = new Pen(Color.FromArgb(A(220), 214, 72, 60), 1.4f)) g.DrawRectangle(p, r.X, r.Y, r.Width, r.Height);
            using (var b = new SolidBrush(Color.FromArgb(A(90), StampRed))) g.FillRectangle(b, r.X, r.Y, r.Width * pct / 100f, r.Height);
            string big = up == null ? "RESTARTING" : (up.Phase == 1 ? "DOWNLOADING " : "INSTALLING ") + pct + "%";
            using (var f = F(Label, 17, FontStyle.Bold)) using (var b = new SolidBrush(Color.FromArgb(A(255), Paper)))
                g.DrawString(big, f, b, r.X + r.Width / 2, r.Y + (r.Height - 22) / 2, c);
            // thin bar along the whole banner
            using (var b = new SolidBrush(Color.FromArgb(A(255), 214, 72, 60))) g.FillRectangle(b, x + 6, y + h - 3, (w - 6) * pct / 100f, 3);
        }
        else
        {
            bool can = !preparing && !checking;
            bool hot = can && hover == "update";
            if (can) hit["update"] = r;
            Color fill = !can ? Color.FromArgb(90, 84, 78) : hot ? Color.FromArgb(214, 52, 50) : StampRed;
            if (can && !hot) fill = Color.FromArgb(fill.R + (int)(18 * pulse), fill.G, fill.B);
            using (var b = new SolidBrush(Color.FromArgb(A(255), fill))) g.FillRectangle(b, r);
            using (var p = new Pen(Color.FromArgb(A(120), 255, 220, 200), 1f)) g.DrawRectangle(p, r.X + 3, r.Y + 3, r.Width - 6, r.Height - 6);
            bool dev = Updater.IsDevFolder(root);
            string big = !u.CanInstall || dev ? "GET THE UPDATE" : updError != null ? "TRY AGAIN" : "UPDATE NOW";
            string small = dev ? "dev folder (.git): opens the download page" : !u.CanInstall ? "opens the download page" :
                           (u.ZipSize / 1048576.0).ToString("0.0", System.Globalization.CultureInfo.InvariantCulture) + " MB  ·  keeps your saves";
            using (var f = F(Label, 20, FontStyle.Bold)) using (var b = new SolidBrush(Color.FromArgb(A(255), Color.White)))
                g.DrawString(big, f, b, r.X + r.Width / 2, r.Y + 7 + (hot ? -1 : 0), c);
            using (var f = F(Label, 11)) using (var b = new SolidBrush(Color.FromArgb(A(230), 255, 226, 214)))
                g.DrawString(small, f, b, r.X + r.Width / 2, r.Y + 35, c);
        }
    }

    float BannerLink(Graphics g, string id, string text, float right, float y, int alpha)
    {
        using (var f = F(Label, 12.5f))
        {
            var sz = g.MeasureString(text, f);
            float x = right - sz.Width;
            hit[id] = new RectangleF(x, y - 2, sz.Width, sz.Height + 4);
            bool hot = hover == id;
            Color col = hot ? Color.White : Color.FromArgb(alpha, 190, 196, 200);
            using (var b = new SolidBrush(col)) g.DrawString(text, f, b, x, y);
            using (var p = new Pen(Color.FromArgb(hot ? 255 : alpha / 2, col), 1f)) g.DrawLine(p, x + 3, y + sz.Height - 2, x + sz.Width - 3, y + sz.Height - 2);
            return x;
        }
    }

    void DrawDropZone(Graphics g, float t)
    {
        using (var b = new SolidBrush(Color.FromArgb(120, 9, 11, 14))) g.FillRectangle(b, TX, TY, TW, TH);
        using (var p = new Pen(StampRed, 2f)) { p.DashPattern = new[] { 7f, 5f }; p.DashOffset = -t * 18; g.DrawRectangle(p, TX + 14, TY + 14, TW - 28, TH - 28); }
        var c = new StringFormat { Alignment = StringAlignment.Center };
        using (var f = F(Serif, 30, FontStyle.Italic)) using (var b = new SolidBrush(Paper)) g.DrawString("Present your disc image", f, b, TX + TW / 2, TY + TH / 2 - 22, c);
    }

    static string Short(string s, int n) { return s.Length <= n ? s : s.Substring(0, n - 1) + "…"; }

    static float Spaced(Graphics g, string s, Font f, Brush b, float x, float y, float sp)
    {
        var fmt = StringFormat.GenericTypographic;
        foreach (char ch in s)
        {
            string c = ch.ToString();
            g.DrawString(c, f, b, x, y, fmt);
            x += (ch == ' ' ? f.Size * 0.3f : g.MeasureString(c, f, 1000, fmt).Width) + sp;
        }
        return x;
    }
    static float SpacedWidth(Graphics g, string s, Font f, float sp)
    {
        var fmt = StringFormat.GenericTypographic; float w = 0;
        foreach (char ch in s) w += (ch == ' ' ? f.Size * 0.3f : g.MeasureString(ch.ToString(), f, 1000, fmt).Width) + sp;
        return w - sp;
    }

    protected override void OnFormClosed(FormClosedEventArgs e)
    {
        closing = true; tick.Stop();
        try { var p = buildProc; if (p != null && !p.HasExited) p.Kill(); } catch { }
        base.OnFormClosed(e);
    }
}
