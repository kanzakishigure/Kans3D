using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Text;
using System.Threading;

namespace Kans.Interop
{
    public static unsafe partial class Host
    {
        private sealed class Instance
        {
            internal PlayContext Context = null!;
            internal object Target = null!;
            internal Entity Owner = null!;
            internal Script? Script => Target as Script;
            internal ulong Handle, ID;
            internal System.Text.Json.Nodes.JsonObject? Pending;
            internal string Class = "";
            internal LinkedListNode<Instance> Node = null!;
            internal bool Initializing, Awake, Active, Started, Removed, Failed, Released;
            internal int Order, Rank;
            internal uint Mask;
            internal bool NeedsStart => (Mask & StartBit) != 0 && !Started;
            internal Joint? BrokenJoint;
        }
        // Bit positions match the source generator's callback table.
        private const uint FixedBits = 1;
        private const uint UpdateBits = 1u << 9;
        private const uint LateBit = 1u << 10;
        private const uint StartBit = 1u << 11;
        private static readonly LinkedList<Instance> s_Instances = new();
        private static readonly Dictionary<ulong, List<Instance>> groups = new();
        private static readonly List<Component> removals = new();
        private static Instance[] ordered = Array.Empty<Instance>(), updates = Array.Empty<Instance>(),
            late = Array.Empty<Instance>(), fixedSteps = Array.Empty<Instance>(), starts = Array.Empty<Instance>();
        private static readonly Dictionary<(ulong, uint), List<Instance>> physics = new();
        private static bool dirty, rankDirty, lateAdded;
        private static int nextRank;
        private static ulong s_NextHandle;
        private static bool s_Playing;
        private static IScriptRegistry? s_Registry;
        private static ScriptContext? s_Context;
        private static string? s_Path;
        // The loaded user assembly, not the context object: only Unload() releases the assembly.
        private static Assembly? s_Assembly;
        private static WeakReference? s_Unloaded;

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        public static int Initialize(NativeApi* native, int nativeSize, ManagedApi* managed, int managedSize)
        {
            try { return InitializeTables(native, nativeSize, managed, managedSize); }
            catch { return -1; }
        }

        public static int InitializeTables(NativeApi* native, int nativeSize, ManagedApi* managed, int managedSize)
        {
            if (native == null || managed == null || nativeSize != sizeof(NativeApi) || managedSize != sizeof(ManagedApi) ||
                native->Version != NativeApi.ApiVersion || native->Size != sizeof(NativeApi) ||
                managed->Version != NativeApi.ApiVersion || managed->Size != sizeof(ManagedApi)) return -1;
            if (native->Log == null || native->HasComponent == null || native->GetTranslation == null ||
                native->SetTranslation == null || native->GetRotation == null || native->SetRotation == null || native->IsKeyPressed == null ||
                native->SetMaterialParameter == null || native->ClearMaterialParameter == null || native->GetMaterialParameter == null || native->AddComponent == null || native->DestroyEntity == null ||
                native->ComponentProperty == null || native->WidgetProperty == null || native->ReadUIEvent == null || native->UIUtility == null || native->AnimationCommand == null || native->ReadAnimationEvent == null || native->TimelineCommand == null || native->ReadTimelineEvent == null || native->PhysicsCommand == null || native->PhysicsQuery == null || native->VfxCommand == null || native->MouseState == null || native->LoadScene == null || native->AudioCommand == null || native->SceneCall == null || native->UIAnimationCommand == null) return -1;
            if (native->AgentCall == null) return -1;
            Scheduler.Initialize();
            InternalCalls.Api = *native;
            if (RuntimeFeature.IsDynamicCodeSupported &&
                System.Environment.GetEnvironmentVariable("KANS_TRACE_ASSEMBLIES") == "1")
            {
                assemblyPaths = new();
                AppDomain.CurrentDomain.AssemblyLoad += LoadedAssembly;
                foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
                    RecordAssembly(assembly);
            }
            *managed = new ManagedApi {
                Version = NativeApi.ApiVersion, Size = (uint)sizeof(ManagedApi), Shutdown = &Shutdown, LoadAssembly = &LoadAssembly,
                ReloadAssembly = &ReloadAssembly, ClassCount = &ClassCount, ClassName = &ClassName,
                ClassExists = &ClassExists, Create = &Create, Destroy = &Destroy, Update = &Update,
                SetPlaying = &SetPlaying, AllocatedBytes = &AllocatedBytes, LastUnloadCollected = &LastUnloadCollected, FixedUpdate = &FixedUpdate, PhysicsEvent = &PhysicsEvent, ControllerHit = &ControllerHit, JointBreak = &JointBreak, Sync = &HierarchyChanged, Fields = &Fields, SceneEvent = &SceneEvent, CollectionCount = &CollectionCount, SpriteEvent = &SpriteAnimator.Dispatch, ProjectCommand = &ProjectCommand,
                CinematicField = &CinematicField, LoadAssemblyBytes = &LoadAssemblyBytes
            };
            if (!RuntimeFeature.IsDynamicCodeSupported) s_Registry = ScriptRegistry.Pending;
            return 0;
        }

        private static void Error(Exception exception, Entity? entity = null, string? name = null, ulong id = 0)
        {
            try { Log.Error($"Script exception entity={entity?.ID ?? id} class={name ?? "<host>"}: {exception}"); }
            catch { /* No exception, including a logger failure, may cross an unmanaged boundary. */ }
        }
        internal static void InvokeTimeline(ulong target, string method, string payload)
        {
            foreach (var i in ordered)
            {
                if (!i.Active || i.Removed || i.Owner.ID != target) continue;
                using var scope = new UI.ScriptScope(i.Context);
                try { s_Registry?.InvokeTimeline(i.Target, method, payload); }
                catch (Exception ex) { Fail(i, ex); }
            }
        }
        // Store strings only. Holding Assembly instances would prevent collectible contexts unloading.
        private static HashSet<(string Name, string Path)>? assemblyPaths;
        private static readonly object assemblyLock = new();

        private static void LoadedAssembly(object? sender, AssemblyLoadEventArgs args) =>
            RecordAssembly(args.LoadedAssembly);

        [UnconditionalSuppressMessage("SingleFile", "IL3000", Justification = "Only CoreCLR games using a private runtime report assembly paths.")]
        private static void RecordAssembly(Assembly assembly)
        {
            if (assembly.IsDynamic) return;
            lock (assemblyLock)
                assemblyPaths?.Add((assembly.FullName ?? "", assembly.Location));
        }

        private static void ReportAssemblies()
        {
            AppDomain.CurrentDomain.AssemblyLoad -= LoadedAssembly;
            HashSet<(string Name, string Path)>? snapshot;
            lock (assemblyLock)
            {
                snapshot = assemblyPaths;
                assemblyPaths = null;
            }
            if (snapshot == null) return;
            foreach (var entry in snapshot)
            {
                var name = System.Text.Json.JsonEncodedText.Encode(entry.Name);
                var path = System.Text.Json.JsonEncodedText.Encode(entry.Path);
                InternalCalls.WriteLog(0, $"Player assembly [\"{name}\",\"{path}\"]");
            }
            InternalCalls.WriteLog(0, "Managed file trace complete");
        }

        private static string Read(byte* text) => Marshal.PtrToStringUTF8((nint)text) ?? "";

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static void Shutdown()
        {
            try
            {
                EndInstances();
                s_Playing = false;
                if (RuntimeFeature.IsDynamicCodeSupported)
                {
                    DetachContext();
                    CollectOldContext();
                    ReportAssemblies();
                    s_Path = null;
                }
            }
            catch (Exception e) { Error(e); }
        }

        private static bool stopping;
        private static void EndInstances(bool reload = false)
        {
            stopping = true;
            try { StopInstances(reload); }
            finally { stopping = false; }
        }

        private static void StopInstances(bool reload)
        {
            RestoreCinematics();
            UI.Playing = false;
            Rebuild();
            foreach (var i in ordered) Disable(i);
            if (reload)
                foreach (var i in ordered) { i.Released = true; Close(i); }
            foreach (var i in ordered) Release(i);
            if (!reload) RunServices(GameService.Phase.Destroy);
            foreach (var service in services) Close(service);
            services.Clear();
            SceneManager.Reset(reload);
            Scheduler.Session.Close();
            EntitySignals.All.Clear();
            Scheduler.Reset();
            UI.SetPlaying(false);
            TimelineEvents.Reset();
            AnimationEvents.Reset();
            SpriteAnimator.ResetHandlers();
            Audio.ResetDeviceEvents();
            MusicSetPlayer.ResetEvents();
            s_Instances.Clear();
            groups.Clear();
            physics.Clear();
            removals.Clear();
            ordered = updates = late = fixedSteps = starts = Array.Empty<Instance>();
            nextRank = 0;
            rankDirty = false;
            dirty = false;
            Scene.Clear();
        }
        private static readonly Dictionary<ulong, Instance> live = new();
        internal static PlayContext Context(ulong handle) => live.TryGetValue(handle, out var i) ? i.Context : Scheduler.Session;
        internal static bool Ending(ulong handle) => live.TryGetValue(handle, out var i) &&
            (i.Removed || i.Owner?.PendingDestroy == true);
        internal static void Report(ulong handle, Exception error, bool disable = true)
        {
            if (error is OperationCanceledException) return;
            if (!live.TryGetValue(handle, out var i)) Error(error);
            else if (disable && !i.Released) Fail(i, error);
            else Error(error, i.Owner, i.Class);
        }
        private static void Close(Instance i)
        {
            i.Context.Close();
            live.Remove(i.Handle);
        }
        private static void Fail(Instance i, Exception error)
        {
            Error(error, i.Owner, i.Class);
            var failedContext = i.Context;
            i.Failed = true;
            if (i.Script != null) Enable(i.Script, false);
            Disable(i);
            failedContext.Close();
        }

        private static void PublishMask(Instance i)
        {
            if ((i.Mask & 0x7f1fe) == 0 || !groups.TryGetValue(i.Owner.ID, out var group)) return;
            uint mask = 0;
            foreach (var sibling in group)
                if (sibling.Active && !sibling.Removed) mask |= sibling.Mask;
            Scene.Call(SceneOp.PhysicsMask, i.Owner.ID, mask & 0x7f1fe);
        }

        private static void Disable(Instance i)
        {
            if (!i.Active) return;
            i.Active = false;
            PublishMask(i);
            dirty = true;
            using var scope = new UI.ScriptScope(i.Context);
            try { i.Script?.InvokeOnDisable(); }
            catch (Exception ex) { Fail(i, ex); }
            finally { i.Context.Unsubscribe(); }
        }

        private static void Release(Instance i)
        {
            if (i.Released) return;
            RestoreCinematics(i);
            i.Released = true;
            Disable(i);
            using var scope = new UI.ScriptScope(i.Context);
            try
            {
                if (i.Awake) i.Script!.InvokeOnDestroy();
            }
            catch (Exception ex) { Error(ex, i.Owner, i.Class); }
            finally { Close(i); }
        }

        private static int Compare(Instance a, Instance b)
        {
            int order = a.Order.CompareTo(b.Order);
            if (order == 0) order = a.Rank.CompareTo(b.Rank);
            return order == 0 ? a.Handle.CompareTo(b.Handle) : order;
        }

        private static void Rebuild()
        {
            if (!dirty) return;
            if (rankDirty)
            {
                // A script spawned during a callback can participate in the next phase.
                ulong* ids = null;
                int count = (int)Scene.Call(SceneOp.ScriptOrder, data: &ids);
                AssignRanks(ids, count);
            }
            Scene.Call(SceneOp.RecordRebuild);
            dirty = lateAdded = false;
            ordered = new Instance[s_Instances.Count];
            s_Instances.CopyTo(ordered, 0);
            for (int n = 1; n < ordered.Length; ++n)
                if (Compare(ordered[n - 1], ordered[n]) > 0)
                {
                    Array.Sort(ordered, Compare);
                    break;
                }
            physics.Clear();
            foreach (var i in ordered)
            {
                if (!i.Active) continue;
                for (uint bit = 2; bit <= (1u << 18); bit <<= 1)
                {
                    if ((bit & 0x7f1fe) == 0 || (i.Mask & bit) == 0) continue;
                    var key = (i.Owner.ID, bit);
                    if (!physics.TryGetValue(key, out var list)) physics[key] = list = new();
                    list.Add(i);
                }
            }
            starts = Array.FindAll(ordered, i => i.Active && i.NeedsStart);
            updates = Array.FindAll(ordered, i => i.Active && (i.Mask & UpdateBits) != 0);
            late = Array.FindAll(ordered, i => i.Active && (i.Mask & LateBit) != 0);
            fixedSteps = Array.FindAll(ordered, i => i.Active && (i.Mask & FixedBits) != 0);
        }

        private static void Activate(Instance i)
        {
            if (i.Released || i.Removed || i.Failed || i.Initializing || !s_Playing) return;
            using var scope = new UI.ScriptScope(i.Context);
            try
            {
                ApplyPending(i);
                if (!i.Awake && i.Owner.ActiveInHierarchy)
                {
                    i.Awake = true;
                    i.Initializing = true;
                    try
                    {
                        i.Script!.InvokeAwake();
                    }
                    finally { i.Initializing = false; }
                }
                if (i.Removed || i.Failed || i.Released) return;
                if (!i.Owner.ActiveInHierarchy || i.Script?.Enabled == false) Disable(i);
                else if (!i.Active)
                {
                    dirty = i.Active = true;
                    lateAdded |= (i.Mask & LateBit) != 0;
                    PublishMask(i);
                    i.Script?.InvokeOnEnable();
                }
            }
            catch (Exception ex) { Fail(i, ex); }
        }

        // Use only the affected subtree for synchronous creation and teardown.
        private static void CollectTree(ulong id, List<Instance> items, bool destroying = false)
        {
            if (destroying) Scene.Resolve(id)!.PendingDestroy = true;
            if (groups.TryGetValue(id, out var group))
            {
                int rank = items.Count;
                foreach (var i in group)
                {
                    i.Rank = rank;
                    items.Add(i);
                }
            }
            ulong count = Scene.Call(SceneOp.Count, id);
            for (ulong n = 0; n < count; ++n)
                CollectTree(Scene.Call(SceneOp.Child, id, n), items, destroying);
        }

        internal static void ActivateTree(ulong id)
        {
            var items = new List<Instance>();
            CollectTree(id, items);
            items.Sort(Compare);
            foreach (var i in items)
                if (i.Pending != null)
                    try { ApplyPending(i); } catch (Exception ex) { Fail(i,ex); }
            foreach (var i in items) Activate(i);
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static void HierarchyChanged(ulong* ids, int count)
        {
            try
            {
                Sync(ids, count);
                foreach (var i in ordered)
                    if (i.Pending != null)
                        try { ApplyPending(i); } catch (Exception ex) { Fail(i,ex); }
                foreach (var i in ordered) Activate(i);
            }
            catch (Exception ex) { Error(ex); }
        }

        private static void Sync(ulong* ids, int count)
        {
            AssignRanks(ids, count);
            Rebuild();
        }

        private static void AssignRanks(ulong* ids, int count)
        {
            rankDirty = false;
            for (int n = 0; n < count; ++n)
            {
                if (!groups.TryGetValue(ids[n], out var group)) continue;
                foreach (var i in group)
                    if (i.Rank != n) { i.Rank = n; dirty = true; }
            }
        }

        internal static void Enable(Script script, bool value)
        {
            if (script.Requested == value) return;
            script.Requested = value;
            if (script.Entity == null || !groups.TryGetValue(script.Entity.ID, out var group)) return;
            foreach (var i in group)
                if (i.Target == script)
                {
                    Scene.Call(SceneOp.EnableScript, script.Entity.ID, i.ID, size: value ? 1 : 0);
                    if (value && i.Failed)
                    {
                        OpenLifetime(i);
                        i.Failed = false;
                    }
                    Activate(i);
                    return;
                }
        }

        internal static T? Find<T>(ulong id, List<T>? results, bool known) where T : class
        {
            if (groups.TryGetValue(id, out var group))
                foreach (var i in group)
                    if (!i.Removed && i.Script is T match)
                    {
                        if (results == null) return match;
                        results.Add(match);
                        known = true;
                    }
            if (!known && s_Registry?.Known(typeof(T)) != true)
                throw new ArgumentException($"Unknown component {typeof(T).FullName}. Use a native component type or a registered Script.");
            return null;
        }

        private static void CheckAttachment(ulong id, bool checkParents = false)
        {
            if (stopping) throw new InvalidOperationException("Cannot add a script while scripts are stopping.");
            if (!s_Playing) throw new InvalidOperationException("Play has stopped");
            if (id == 0) throw new ArgumentException("Invalid entity");
            // Before queued destruction runs, only the root is marked. Check the current
            // parents when adding a component, since a child can move before the queue drains.
            for (; id != 0; id = checkParents ? Scene.Call(SceneOp.Parent, id) : 0)
                if (Scene.Resolve(id)!.PendingDestroy)
                    throw new InvalidOperationException("Cannot add a script while the entity is being destroyed.");
        }

        internal static T Add<T>(Entity entity) where T : Component, new()
        {
            CheckAttachment(entity.ID, checkParents: true);
            string name = s_Registry?.NameFor(typeof(T)) ??
                throw new ArgumentException($"Unknown component {typeof(T).FullName}. Use a native component type or a registered Script.");
            ulong id = Scene.Text(SceneOp.AppendScript, name, entity.ID);
            if (id == 0) throw new InvalidOperationException($"Cannot add {name}");
            Instance i;
            try { i = Attach(entity.ID, name, id, true); }
            catch
            {
                Scene.Call(SceneOp.RemoveScript, entity.ID, id);
                throw;
            }
            Activate(i);
            return (T)i.Target;
        }

        internal static void Remove(Component component)
        {
            if (component is Transform) throw new InvalidOperationException("Every entity requires its Transform. Destroy the entity to remove it.");
            if (component.RemovalQueued) return;
            component.RemovalQueued = true;
            removals.Add(component);
            if (groups.TryGetValue(component.Entity.ID, out var group))
                for (int n = 0; n < group.Count; ++n)
                    if (component is ScriptComponent || group[n].Target == component)
                    {
                        group[n].Removed = true;
                        Disable(group[n]);
                        group[n].Context.Unsubscribe();
                    }
        }

        private static void Flush()
        {
            if (removals.Count == 0) return;
            // Destruction follows phase order even if requests arrived in reverse.
            int processed = 0;
            while (processed < removals.Count)
            {
                int end = removals.Count;
                Rebuild();
                foreach (var i in ordered)
                {
                    if (!i.Removed || i.Released) continue;
                    Release(i);
                    var group = groups[i.Owner.ID];
                    group.Remove(i);
                    if (group.Count == 0) groups.Remove(i.Owner.ID);
                    s_Instances.Remove(i.Node);
                    dirty = true;
                }
                while (processed < end)
                {
                    var component = removals[processed++];
                    component.RemovalQueued = false;
                    ulong id = component.Entity.ID;
                    if (component is Script script) Scene.Call(SceneOp.RemoveScript, id, script.InstanceID);
                    else Scene.Call(SceneOp.RemoveNative, id, component.NativeID);
                }
            }
            removals.Clear();
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static int LoadAssembly(byte* path)
        {
            try
            {
                if (s_Playing || !RuntimeFeature.IsDynamicCodeSupported) return -1;
                return LoadHosted(Read(path));
            }
            catch (Exception e) { Error(e); return -1; }
        }
        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static int LoadAssemblyBytes(byte** names, byte** data, int* lengths, int count)
        {
            try
            {
                if (s_Playing || !RuntimeFeature.IsDynamicCodeSupported || count <= 0 || names == null || data == null || lengths == null) return -1;
                var images = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
                for (int i = 0; i < count; ++i)
                {
                    if (names[i] == null || data[i] == null || lengths[i] <= 0) return -1;
                    images.Add(Read(names[i]), new ReadOnlySpan<byte>(data[i], lengths[i]).ToArray());
                }
                return LoadHosted(count == 1 ? Read(names[0]) : "GameScripts", images);
            }
            catch (Exception e) { Error(e); return -1; }
        }
        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static int ReloadAssembly()
        {
            try
            {
                if (!RuntimeFeature.IsDynamicCodeSupported || s_Path == null) return -1;
                return LoadHosted(s_Path);
            }
            catch (Exception e) { Error(e); return -1; }
        }

        // Dynamic loading is confined to the hosted cold path. NativeAOT removes this branch.
        [UnconditionalSuppressMessage("Trimming", "IL2026", Justification = "Only called when dynamic code is supported; JIT assemblies are not trimmed.")]
        [UnconditionalSuppressMessage("AOT", "IL3050", Justification = "Only called when RuntimeFeature.IsDynamicCodeSupported.")]
        [MethodImpl(MethodImplOptions.NoInlining)]
        private static int LoadHosted(string path, Dictionary<string, byte[]>? images = null, bool inspect = false)
        {
            if (images == null) path = Path.GetFullPath(path);
            var candidate = new ScriptContext(path, images);
            try
            {
                ScriptRegistry.Pending = null;
                using var bytes = new MemoryStream(images == null ? File.ReadAllBytes(path) : images[path]);
                string symbols = Path.ChangeExtension(path, ".pdb");
                using var pdb = images == null && File.Exists(symbols) ? new MemoryStream(File.ReadAllBytes(symbols)) : null;
                Assembly assembly = pdb == null ? candidate.LoadFromStream(bytes) : candidate.LoadFromStream(bytes, pdb);
                if (images != null)
                {
                    // Resolve every reference before replacing the current registry, even for
                    // code paths the first scene never executes.
                    foreach (var key in images.Keys)
                    {
                        var library = key == path ? assembly : candidate.LoadFromAssemblyName(new AssemblyName(key));
                        if (AssemblyLoadContext.GetLoadContext(library) != candidate ||
                            !string.Equals(library.GetName().Name, key, StringComparison.OrdinalIgnoreCase))
                            throw new BadImageFormatException($"Unexpected assembly identity for {key}");
                        foreach (var reference in library.GetReferencedAssemblies())
                            candidate.LoadFromAssemblyName(reference);
                    }
                }
                // Forces the generated module initializer, without scanning types or methods.
                RuntimeHelpers.RunModuleConstructor(assembly.ManifestModule.ModuleHandle);
                var registry = ScriptRegistry.Pending ?? throw new InvalidOperationException("No generated script registry. Reference KansScriptCore.Generators as an analyzer.");
                ScriptRegistry.Pending = null;
#if !KANS_GAME
                if (inspect)
                {
                    inspection = (candidate, registry);
                    return 0;
                }
#endif
                Flush();
                RestoreCinematics();
                var saved = SaveInstances();
                EndInstances(s_Playing);
                DetachContext();
                s_Context = candidate;
                s_Assembly = assembly;
                ++agentGeneration;
                s_Registry = registry;
                s_Path = images == null ? path : null;
                if (s_Playing)
                {
                    Scene.Call(SceneOp.Render, 0, 60028);
                    ResumeInstances(saved);
                }
            }
            catch
            {
                ScriptRegistry.Pending = null;
                candidate.Unload();
                throw;
            }
            CollectOldContext();
            return 0;
        }

#if !KANS_GAME
        private static (ScriptContext Context, IScriptRegistry Registry)? inspection;
        private static PlayContext? inspectionLifetime;
#endif

        private sealed class ScriptContext : AssemblyLoadContext
        {
            private readonly AssemblyDependencyResolver? m_Resolver;
            private readonly Dictionary<string, byte[]>? m_Images;
            internal ScriptContext(string path, Dictionary<string, byte[]>? images) : base(isCollectible: true)
            {
                m_Images = images;
                if (images == null) m_Resolver = new(path);
            }
            [UnconditionalSuppressMessage("Trimming", "IL2026", Justification = "Only used by the JIT-only collectible loader.")]
            [UnconditionalSuppressMessage("AOT", "IL3050", Justification = "Only used by the JIT-only collectible loader.")]
            [UnconditionalSuppressMessage("SingleFile", "IL3000", Justification = "Only the private folder runtime loads assemblies.")]
            protected override Assembly? Load(AssemblyName name)
            {
                if (name.Name == typeof(Entity).Assembly.GetName().Name) return typeof(Entity).Assembly;
                if (m_Images != null)
                {
                    if (name.Name == null) throw new FileLoadException(name.FullName);
                    if (!m_Images.TryGetValue(name.Name, out var image))
                    {
                        var framework = Default.LoadFromAssemblyName(name);
                        if (Path.GetDirectoryName(framework.Location) != Path.GetDirectoryName(typeof(object).Assembly.Location))
                            throw new FileLoadException($"Missing package dependency {name.FullName}");
                        return framework;
                    }
                    using var stream = new MemoryStream(image);
                    return LoadFromStream(stream);
                }
                string? path = m_Resolver!.ResolveAssemblyToPath(name);
                // Stream loading avoids locks on Windows and allows the next build to replace DLLs.
                if (path == null) return null;
                using var bytes = new MemoryStream(File.ReadAllBytes(path));
                return LoadFromStream(bytes);
            }
            protected override nint LoadUnmanagedDll(string name)
            {
                string? path = m_Resolver?.ResolveUnmanagedDllToPath(name);
                return path == null ? 0 : LoadUnmanagedDllFromPath(path);
            }
        }
        [MethodImpl(MethodImplOptions.NoInlining)]
        private static void DetachContext()
        {
            fieldTables.Clear();
            ClearTests();
            tables.Clear();
            warnings.Clear();
            s_Registry = null;
            ScriptRegistry.Pending = null;
            if (s_Context == null) return;
            s_Unloaded = new WeakReference(s_Assembly ?? (object)s_Context);
            s_Context.Unload();
            s_Context = null;
            s_Assembly = null;
        }
        private static void CollectOldContext()
        {
            for (int attempt = 0; s_Unloaded?.IsAlive == true && attempt < 10; ++attempt)
            {
                // Do not wait indefinitely for script finalizers; an uncooperative finalizer
                // must result in a warning instead of blocking the editor reload.
                GC.Collect();
                if (s_Unloaded.IsAlive) Thread.Sleep(10);
            }
            if (s_Unloaded?.IsAlive == true) Log.Warn("Previous script AssemblyLoadContext is still alive after bounded collection.");
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static int ClassCount() { try { return s_Registry?.Names.Length ?? 0; } catch (Exception e) { Error(e); return 0; } }
        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static int ClassName(int index, byte* buffer, int capacity)
        {
            try
            {
                string name = s_Registry!.Names[index];
                int size = Encoding.UTF8.GetByteCount(name) + 1;
                if (buffer != null && capacity >= size)
                {
                    Encoding.UTF8.GetBytes(name, new Span<byte>(buffer, capacity - 1));
                    buffer[size - 1] = 0;
                }
                return size;
            }
            catch (Exception e) { Error(e); return -1; }
        }
        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static int ClassExists(byte* name)
        {
            try
            {
                var key = Read(name);
                if (s_Registry == null || Array.IndexOf(s_Registry.Names, key) < 0) return 0;
                return 2;
            }
            catch (Exception e) { Error(e); return 0; }
        }
        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static ulong Create(ulong id, byte* name, ulong instanceID, int enabled)
        {
            string? key = null;
            try { key = Read(name); return Attach(id, key, instanceID, enabled != 0).Handle; }
            catch (Exception ex) { Error(ex, null, key, id); return 0; }
        }

        private static void OpenLifetime(Instance i)
        {
            i.Context = new(i.Handle, i.Order);
            i.Context.Label = $"entity={i.Owner.ID} class={i.Class}";
            if (i.Script != null) i.Script.Lifetime = i.Context;
        }

        private static Instance Attach(ulong id, string name, ulong instanceID, bool enabled)
        {
            CheckAttachment(id);
            if (!groups.TryGetValue(id, out var group)) group = new();
            if (s_Registry != null && Array.IndexOf(s_Registry.ServiceNames, name) >= 0)
                throw new ArgumentException("Services cannot be attached to an entity");
            FieldsFor(name);
            var target = s_Registry?.Create(name) ?? throw new ArgumentException($"Unknown script {name}");
            var owner = Scene.Resolve(id)!;
            if (target is Script script)
            {
                script.Entity = owner;
                script.InstanceID = instanceID;
                script.Requested = enabled;
            }
            var i = new Instance { Target = target, Owner = owner, ID = instanceID, Class = name,
                Handle = ++s_NextHandle, Mask = s_Registry!.CallbackMask(target), Order = s_Registry.Order(target),
                Rank = group.Count == 0 ? nextRank++ : group[0].Rank };
            OpenLifetime(i);
            live.Add(i.Handle, i);
            if ((i.Mask & 256) != 0) i.BrokenJoint = new Joint { Entity = owner };
            if (group.Count == 0) rankDirty = true;
            group.Add(i);
            groups[id] = group;
            i.Node = s_Instances.AddLast(i);
            dirty = true;
            return i;
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static void Destroy(ulong id, int subtree)
        {
            try
            {
                Scene.Resolve(id)!.PendingDestroy = true;
                if (subtree == 0 && groups.TryGetValue(id, out var group) && group.Count == 1)
                {
                    var item = group[0];
                    item.Removed = true;
                    Release(item);
                    groups.Remove(id);
                    s_Instances.Remove(item.Node);
                    dirty = true;
                }
                else if (subtree != 0 || groups.ContainsKey(id))
                {
                    var items = new List<Instance>();
                    CollectTree(id, items, destroying: true);
                    items.Sort(Compare);
                    foreach (var i in items) i.Removed = true;
                    foreach (var i in items) Disable(i);
                    foreach (var i in items)
                    {
                        Release(i);
                        groups.Remove(i.Owner.ID);
                        s_Instances.Remove(i.Node);
                        dirty = true;
                    }
                }
                if (EntitySignals.All.Remove(id, out var signals))
                {
                    signals.Destroy.Invoke(Scene.Resolve(id)!);
                    signals.Clear();
                }
                Scene.Forget(id);
            }
            catch (Exception e) { Error(e); }
        }

        private static bool Ready(Instance i) => i.Active && !i.Removed && !i.Owner.PendingDestroy;

        private static void RunStarts(IReadOnlyList<Instance> phase)
        {
            for (int n = 0; n < phase.Count; ++n)
            {
                var i = phase[n];
                if (!i.NeedsStart || !Ready(i)) continue;
                i.Started = true;
                using var scope = new UI.ScriptScope(i.Context);
                try { i.Script!.InvokeStart(); }
                catch (Exception ex) { Fail(i, ex); }
            }
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static void Update(ulong* handles, int count, float ts)
        {
            try
            {
                if (!s_Playing) return;
                if (dirty || rankDirty) Sync(handles, count);
                RuntimeAsset.CollectForgotten();
                InputAction.Advance(false);
                UI.Drain();
                Input.DispatchConnections();
                AnimationEvents.Drain();
                TimelineEvents.Drain();
                Audio.DispatchDeviceChange();
                MusicSetPlayer.DispatchEvents();
                Rebuild();
                RunServices(GameService.Phase.Update);
                var frame = updates;
                Time.Step = ts;
                RunStarts(starts);
                starts = Array.Empty<Instance>();
                foreach (var i in frame)
                {
                    if (i.NeedsStart) continue;
                    if (!Ready(i)) continue;
                    using var scope = new UI.ScriptScope(i.Context);
                    try
                    {
                        i.Script!.InvokeUpdate();
                    }
                    catch (Exception ex) { Fail(i, ex); }
                }
                Scheduler.Pump(Wait.Phase.Update);
                if (late.Length != 0 || lateAdded) Rebuild();
                RunServices(GameService.Phase.LateUpdate);
                var end = late;
                RunStarts(end);
                foreach (var i in end)
                {
                    if (i.NeedsStart || !Ready(i)) continue;
                    using var scope = new UI.ScriptScope(i.Context);
                    try { i.Script!.InvokeLateUpdate(); }
                    catch (Exception ex) { Fail(i, ex); }
                }
                Scheduler.Pump(Wait.Phase.End);
                Flush();
            }
            catch (Exception ex) { Error(ex); }
            finally { Time.Step = null; }
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static void FixedUpdate(ulong* handles, int count, float dt)
        {
            try
            {
                if (!s_Playing) return;
                if (dirty || rankDirty) Sync(handles, count);
                InputAction.Advance(true);
                ++Scheduler.FixedStep;
                Time.Step = dt;
                RunServices(GameService.Phase.FixedUpdate);
                var phase = fixedSteps;
                RunStarts(phase);
                foreach (var i in phase)
                {
                    if (!Ready(i)) continue;
                    using var scope = new UI.ScriptScope(i.Context);
                    try
                    {
                        i.Script!.InvokeFixedUpdate();
                    }
                    catch (Exception ex) { Fail(i, ex); }
                }
                Scheduler.Pump(Wait.Phase.Fixed);
            }
            catch (Exception ex) { Error(ex); }
            finally { Time.Step = null; }
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static void PhysicsEvent(ulong id, PhysicsEventData* data)
        {
            try
            {
                if (data->Trigger >= 2)
                {
                    int slot = data->Phase == 3 ? 6 : data->Phase + (data->Trigger == 3 ? 3 : 0);
                    Rebuild();
                    if (!physics.TryGetValue((id, 1u << (12 + slot)), out var listeners)) return;
                    RunStarts(listeners);
                    var collision = new Collision2D(data);
                    foreach (var listener in listeners)
                    {
                        if (!Ready(listener)) continue;
                        using var scope = new UI.ScriptScope(listener.Context);
                        try { listener.Script!.PhysicsEvent2D(slot, collision); }
                        catch (Exception ex) { Fail(listener, ex); }
                    }
                    return;
                }
                uint bit = 1u << (data->Phase + (data->Trigger != 0 ? 4 : 1));
                Rebuild();
                if (EntitySignals.All.TryGetValue(id, out var signals))
                {
                    var other = Scene.Resolve(data->Other)!;
                    if (data->Trigger != 0) signals.Trigger[data->Phase].Invoke(other);
                    else if (signals.Collision[data->Phase].Any)
                        signals.Collision[data->Phase].Invoke(new(other, Scene.Resolve(data->Collider)!,
                            Scene.Resolve(data->OtherCollider)!, new ReadOnlySpan<ContactPoint>(data->Contacts, data->Count).ToArray(),
                            data->Impulse, data->RelativeVelocity, data->Removed != 0));
                }
                if (!physics.TryGetValue((id, bit), out var targets)) return;
                RunStarts(targets);
                foreach (var i in targets)
                {
                    if (!Ready(i)) continue;
                    using var scope = new UI.ScriptScope(i.Context);
                    try
                    {
                        var other = Scene.Resolve(data->Other)!;
                        if (data->Trigger != 0)
                        {
                            i.Script!.TriggerEvent(data->Phase, other);
                        }
                        else
                        {
                            var collision = new Collision(other, Scene.Resolve(data->Collider)!, Scene.Resolve(data->OtherCollider)!,
                                new ReadOnlySpan<ContactPoint>(data->Contacts, data->Count), data->Impulse, data->RelativeVelocity, data->Removed != 0);
                            i.Script!.PhysicsEvent(data->Phase, collision);
                        }
                    }
                    catch (Exception ex) { Fail(i, ex); }
                }
            }
            catch (Exception ex) { Error(ex); }
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static void ControllerHit(ulong id, ControllerHitData* data)
        {
            try
            {
                Rebuild();
                if (EntitySignals.All.TryGetValue(id, out var signals))
                    signals.Hit.Invoke(new(Scene.Resolve(data->Collider)!, Scene.Resolve(data->Body)!,
                        data->Point, data->Normal, data->MoveDirection, data->MoveLength));
                if (!physics.TryGetValue((id, 128u), out var targets)) return;
                RunStarts(targets);
                foreach (var i in targets)
                {
                    if (!Ready(i)) continue;
                    using var scope = new UI.ScriptScope(i.Context);
                    try
                    {
                        var hit = new ControllerColliderHit(Scene.Resolve(data->Collider)!, Scene.Resolve(data->Body)!,
                            data->Point, data->Normal, data->MoveDirection, data->MoveLength);
                        i.Script!.ControllerHit(hit);
                    }
                    catch (Exception ex) { Fail(i, ex); }
                }
            }
            catch (Exception ex) { Error(ex); }
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static void JointBreak(ulong handle, ulong id)
        {
            try
            {
                Rebuild();
                if (EntitySignals.All.TryGetValue(id, out var signals))
                    signals.Break.Invoke(new Joint { Entity = Scene.Resolve(id)! });
                if (!physics.TryGetValue((id, 256u), out var targets)) return;
                RunStarts(targets);
                foreach (var i in targets)
                {
                    if (!Ready(i)) continue;
                    using var scope = new UI.ScriptScope(i.Context);
                    try
                    {
                        i.Script!.JointBreak(i.BrokenJoint!);
                    }
                    catch (Exception ex) { Fail(i, ex); }
                }
            }
            catch (Exception ex) { Error(ex); }
        }

        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static void SetPlaying(int playing)
        {
            try
            {
                s_Playing = playing != 0;
                if (!s_Playing) EndInstances();
                else
                {
                    // The player can load the host on a worker. Services and scripts run on this thread.
                    Scheduler.Initialize();
                    UI.SetPlaying(true);
                    StartServices();
                }
            }
            catch (Exception e) { Error(e); }
        }
        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static long AllocatedBytes()
        { try { return GC.GetAllocatedBytesForCurrentThread(); } catch { return -1; } }
        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static int CollectionCount(int generation)
        { try { return GC.CollectionCount(generation); } catch { return -1; } }
        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        private static int LastUnloadCollected()
        { try { return s_Unloaded == null ? -1 : s_Unloaded.IsAlive ? 0 : 1; } catch { return -1; } }
    }
}
