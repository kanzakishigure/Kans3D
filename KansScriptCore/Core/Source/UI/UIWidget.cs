using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using Kans.Interop;

namespace Kans
{
    public readonly record struct UIItem(string Text, string TextKey = "");
    public enum UIFillDirection { LeftToRight, RightToLeft, TopToBottom, BottomToTop }
    public enum UIWidgetType { Panel, Image, Text, UIInstance, Button, Toggle, Slider, ScrollView, InputField, BackgroundBlur, ListView, Dropdown, ProgressBar, Tabs }
    public readonly struct UIRect
    {
        public Vector2 Position { get; }
        public Vector2 Size { get; }
        public UIRect(Vector2 position, Vector2 size) { Position = position; Size = size; }
    }
    /// <summary>A path-based instance handle that survives asset rebuilds. Except IsValid,
    /// member access throws InvalidOperationException after removal or the end of Play.</summary>
    public class UIWidget
    {
        internal ulong EntityID;
        internal bool Screen;
        internal string HandlePath = "", Key = "";
        internal int Generation;
        internal virtual int ExpectedType => -2;
        internal UIWidget() { }
        internal unsafe int AnimationCommand(int operation, string name, ref ulong ticket)
        {
            if (operation < 6 && (!UI.Playing || Generation != UI.Generation)) return 0;
            fixed (ulong* id = &ticket)
            {
                if (operation >= 6) return InternalCalls.Api.UIAnimationCommand(operation, null, null, id);
                fixed (byte* path = Properties.Utf8(HandlePath), key = Properties.Utf8(Key), clip = Properties.Utf8(name))
                {
                    WidgetAddress address = new() { Entity = EntityID, Screen = Screen ? 1 : 0, Path = path, Key = key };
                    return InternalCalls.Api.UIAnimationCommand(operation, &address, clip, id);
                }
            }
        }
        private bool Command(int operation, string name)
        {
            ulong ticket = 0;
            return AnimationCommand(operation, name, ref ticket) > 0;
        }
        public bool PlayAnimation(string name) => Command(0, name);
        public bool StopAnimation(string name) => Command(1, name);
        public bool IsAnimationPlaying(string name) => Command(2, name);
        public Task<bool> PlayAnimationAsync(string name, CancellationToken token = default) => RunAnimation(3, name, token);
        internal async Task<bool> RunAnimation(int operation, string name, CancellationToken token)
        {
            ulong ticket = 0;
            if (AnimationCommand(operation, name, ref ticket) <= 0) return false;
            if (ticket == 0) return true;
            try
            {
                int result = 0;
                await Wait.Until(() => (result = AnimationCommand(6, "", ref ticket)) != 0, token);
                return result > 0;
            }
            finally
            {
                AnimationCommand(7, "", ref ticket);
            }
        }
        internal static UIWidget? Resolve(ulong entity, bool screen, string path)
        {
            var w = new UIWidget { EntityID = entity, Screen = screen, HandlePath = path, Generation = UI.Generation };
            if (!w.IsValid) return null;
            w.Key = Properties.ReadString(0, 0, w, "Key");
            return w;
        }
        internal void Check()
        {
            if (!IsValid) throw new InvalidOperationException($"UI widget '{HandlePath}' on entity {EntityID} no longer exists or belongs to an ended Play session.");
        }
        internal unsafe bool IsCurrentEventTarget
        {
            get
            {
                PropertyValue v = default;
                return IsValid && Scene.Call(SceneOp.Pending,EntityID)==0 && Properties.Call(0, 0, this, "EventValid", false, ref v, null) > 0 && v.Integer != 0;
            }
        }
        public bool IsValid
        {
            get
            {
                if (!UI.Playing || Generation != UI.Generation) return false;
                PropertyValue v = default;
                return Properties.Call(0, 0, this, "Type", false, ref v, null) > 0 && (ExpectedType == -2 || v.Integer == ExpectedType);
            }
        }
        internal PropertyValue Read(string name)
        {
            Check();
            PropertyValue v = default;
            Properties.Check(Properties.Call(0, 0, this, name, false, ref v, null), name);
            return v;
        }
        internal void Write(string name, PropertyValue value)
        {
            Check();
            Properties.Check(Properties.Call(0, 0, this, name, true, ref value, null), name);
        }
        internal string ReadText(string name) { Check(); return Properties.ReadString(0, 0, this, name); }
        internal void WriteText(string name, string text)
        {
            Check();
            PropertyValue v = default;
            Properties.Check(Properties.Call(0, 0, this, name, true, ref v, Properties.Utf8(text)), name);
        }
        public string NavUp
        {
            get => ReadText("NavUp");
            set => WriteText("NavUp", value);
        }
        public string NavDown
        {
            get => ReadText("NavDown");
            set => WriteText("NavDown", value);
        }
        public string NavLeft
        {
            get => ReadText("NavLeft");
            set => WriteText("NavLeft", value);
        }
        public string NavRight
        {
            get => ReadText("NavRight");
            set => WriteText("NavRight", value);
        }
        public string Tooltip { get => ReadText("Tooltip"); set => WriteText("Tooltip", value); }
        public string TooltipKey { get => ReadText("TooltipKey"); set => WriteText("TooltipKey", value); }
        public string Name => ReadText("Name");
        public string CursorTexture { get => ReadText("CursorTexture"); set => WriteText("CursorTexture", value); }
        public Vector2 CursorHotspot { get => Properties.V2(Read("CursorHotspot")); set => Write("CursorHotspot", Properties.Value(value)); }
        public MaterialAsset? Material
        {
            get => AssetHandle.TryParse(ReadText("Material"), out var handle) ? new MaterialAsset(handle) : null;
            set => WriteText("Material", value?.Handle.ToString() ?? "");
        }
        public void ClearMaterialOverride() => Write("ClearMaterialOverride", default);
        private PropertyValue Parameter(string property, bool write, PropertyValue value)
        {
            Check();
            int result = Properties.Call(0, 0, this, property, write, ref value, null);
            if (result < -1)
            {
                // Native code returns the negative UTF-8 buffer size only for a detailed diagnostic.
                byte[] message = new byte[-result];
                int repeated = Properties.Call(0, 0, this, property, write, ref value, message);
                if (repeated == result)
                    throw new ArgumentException(System.Text.Encoding.UTF8.GetString(message, 0, message.Length - 1));
                result = repeated;
            }
            Properties.Check(result, property);
            return value;
        }
        public void SetMaterialParameter(string name, float value) =>
            Parameter("MaterialSet.1." + name, true, new() { X = value });
        public void SetMaterialParameter(string name, Vector2 value) =>
            Parameter("MaterialSet.2." + name, true, Properties.Value(value));
        public void SetMaterialParameter(string name, Vector3 value) =>
            Parameter("MaterialSet.3." + name, true, new() { X = value.X, Y = value.Y, Z = value.Z });
        public void SetMaterialParameter(string name, Vector4 value) =>
            Parameter("MaterialSet.4." + name, true, Properties.Value(value));
        public bool TryGetMaterialParameter(string name, out Vector4 value)
        {
            var result = Parameter("MaterialGet." + name, false, default);
            value = Properties.V4(result);
            return result.Integer != 0;
        }
        public void ClearMaterialParameter(string name) => Parameter("MaterialClear." + name, true, default);
        public StringTableAsset? StringTable
        {
            get => AssetHandle.TryParse(ReadText("StringTable"), out var handle) ? new StringTableAsset(handle) : null;
            set => WriteText("StringTable", value?.Handle.ToString() ?? "");
        }
        public UIStyle? TooltipStyle
        {
            get => AssetHandle.TryParse(ReadText("TooltipStyle"), out var handle) ? new UIStyle(handle) : null;
            set => WriteText("TooltipStyle", value?.Handle.ToString() ?? "");
        }
        public UIStyle? Style
        {
            get => AssetHandle.TryParse(ReadText("Style"), out var handle) ? new UIStyle(handle) : null;
            set => WriteText("Style", value?.Handle.ToString() ?? "");
        }
        public string Path { get { Check(); return HandlePath; } }
        public bool Visible { get => Read("Visible").Integer != 0; set => Write("Visible", new() { Integer = value ? 1 : 0 }); }
        public bool Enabled { get => Read("Enabled").Integer != 0; set => Write("Enabled", new() { Integer = value ? 1 : 0 }); }
        public bool Interactable { get => Read("Interactable").Integer != 0; set => Write("Interactable", new() { Integer = value ? 1 : 0 }); }
        public float Opacity { get => Read("Opacity").X; set => Write("Opacity", new() { X = value }); }
        /// <summary>Axis-aligned position and size after layout, in canvas pixels.</summary>
        public UIRect Rect { get { var v = Read("Rect"); return new(new(v.X, v.Y), new(v.Z - v.X, v.W - v.Y)); } }
        public Vector2 Position { get => Properties.V2(Read("Position")); set => Write("Position", Properties.Value(value)); }
        public Vector2 Size { get => Properties.V2(Read("Size")); set => Write("Size", Properties.Value(value)); }
        public IReadOnlyList<UIWidget> Children
        {
            get
            {
                int count = (int)Read("ChildCount").Integer;
                var result = new List<UIWidget>(count);
                for (int i = 0; i < count; ++i)
                {
                    string path = Properties.ReadString(0, 0, this, "ChildPath", i);
                    var child = Resolve(EntityID, Screen, path);
                    if (child != null) result.Add(child);
                }
                return result.AsReadOnly();
            }
        }
        public UIWidget AddChild(UIWidgetType type, string name)
        {
            if (type == UIWidgetType.UIInstance) throw new ArgumentException("Use Instantiate for UI assets.", nameof(type));
            return CreateChild((int)type, name);
        }
        public UIWidget Instantiate(UIAsset uiAsset, string name) => CreateChild(3, name, uiAsset.Handle.ToString());
        private UIWidget CreateChild(int type, string name, string asset = "")
        {
            Check();
            if (string.IsNullOrEmpty(name) || name.Contains('/') || name.Contains('\0')) throw new ArgumentException("Invalid widget name.", nameof(name));
            PropertyValue value = new() { Integer = type };
            Properties.Check(Properties.Call(0, 0, this, "AddChild." + asset, true, ref value, Properties.Utf8(name)), "AddChild");
            return Find(name) ?? throw new InvalidOperationException("Cannot resolve new UI widget.");
        }
        public bool Remove()
        {
            if (!IsValid || HandlePath.Length == 0) return false;
            PropertyValue value = default;
            if (Properties.Call(0, 0, this, "Remove", true, ref value, null) <= 0) return false;
            UI.Forget(this);
            return true;
        }
        public UIWidget? Find(string path)
        {
            Check();
            ArgumentNullException.ThrowIfNull(path);
            if (path.Length == 0) return this;
            return Resolve(EntityID, Screen, HandlePath.Length == 0 ? path : HandlePath + "/" + path);
        }
        /// <summary>Returns null when the current widget has a different type.</summary>
        public T? As<T>() where T : UIWidget
        {
            int type = (int)Read("Type").Integer;
            UIWidget? view = typeof(T) == typeof(UIWidget) ? new UIWidget() :
                typeof(T) == typeof(UIListView) && type == 10 ? new UIListView() :
                typeof(T) == typeof(UIDropdown) && type == 11 ? new UIDropdown() :
                typeof(T) == typeof(UIProgressBar) && type == 12 ? new UIProgressBar() :
                typeof(T) == typeof(UITabs) && type == 13 ? new UITabs() :
                typeof(T) == typeof(UIBackgroundBlur) && type == 9 ? new UIBackgroundBlur() :
                typeof(T) == typeof(UIPanel) && type == 0 ? new UIPanel() :
                typeof(T) == typeof(UIText) && type == 2 ? new UIText() :
                typeof(T) == typeof(UIImage) && type == 1 ? new UIImage() :
                typeof(T) == typeof(UIButton) && type == 4 ? new UIButton() :
                typeof(T) == typeof(UIToggle) && type == 5 ? new UIToggle() :
                typeof(T) == typeof(UISlider) && type == 6 ? new UISlider() :
                typeof(T) == typeof(UIScrollView) && type == 7 ? new UIScrollView() :
                typeof(T) == typeof(UIInputField) && type == 8 ? new UIInputField() : null;
            if (view == null) return null;
            view.EntityID = EntityID; view.Screen = Screen; view.HandlePath = HandlePath; view.Key = Key; view.Generation = Generation;
            return (T)view;
        }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task CancelledAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => Cancelled += h, h => Cancelled -= h, token);
        public event Action Cancelled
        {
            add => Subscribe(UIEventType.Cancelled, value);
            remove => Unsubscribe(UIEventType.Cancelled, value);
        }
        public void Focus() => Write("Focus", default);
        public bool IsFocused => Read("IsFocused").Integer != 0;
        internal void Subscribe(UIEventType type, Delegate? handler) { Check(); if (handler != null) UI.Subscribe(this, type, handler); }
        internal void Unsubscribe(UIEventType type, Delegate? handler) { if (handler != null) UI.Unsubscribe(this, type, handler); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task PointerEnterAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => PointerEnter += h, h => PointerEnter -= h, token);
        public event Action PointerEnter { add => Subscribe(UIEventType.PointerEnter, value); remove => Unsubscribe(UIEventType.PointerEnter, value); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task PointerExitAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => PointerExit += h, h => PointerExit -= h, token);
        public event Action PointerExit { add => Subscribe(UIEventType.PointerExit, value); remove => Unsubscribe(UIEventType.PointerExit, value); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task PointerDownAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => PointerDown += h, h => PointerDown -= h, token);
        public event Action PointerDown { add => Subscribe(UIEventType.PointerDown, value); remove => Unsubscribe(UIEventType.PointerDown, value); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task PointerUpAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => PointerUp += h, h => PointerUp -= h, token);
        public event Action PointerUp { add => Subscribe(UIEventType.PointerUp, value); remove => Unsubscribe(UIEventType.PointerUp, value); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task FocusedAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => Focused += h, h => Focused -= h, token);
        public event Action Focused { add => Subscribe(UIEventType.Focused, value); remove => Unsubscribe(UIEventType.Focused, value); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task BlurredAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => Blurred += h, h => Blurred -= h, token);
        public event Action Blurred { add => Subscribe(UIEventType.Blurred, value); remove => Unsubscribe(UIEventType.Blurred, value); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task DragBeginAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => DragBegin += h, h => DragBegin -= h, token);
        public event Action DragBegin { add => Subscribe(UIEventType.DragBegin, value); remove => Unsubscribe(UIEventType.DragBegin, value); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task<Vector2> DragAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen<Vector2>(h => Drag += h, h => Drag -= h, token);
        public event Action<Vector2> Drag { add => Subscribe(UIEventType.Drag, value); remove => Unsubscribe(UIEventType.Drag, value); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task DragEndAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => DragEnd += h, h => DragEnd -= h, token);
        public event Action DragEnd { add => Subscribe(UIEventType.DragEnd, value); remove => Unsubscribe(UIEventType.DragEnd, value); }
    }
    public sealed class UIText : UIWidget
    {
        internal override int ExpectedType => 2;
        public string TextKey { get => ReadText("TextKey"); set => WriteText("TextKey", value); }
        public event Action<string> LinkClicked { add => Subscribe(UIEventType.LinkClicked, value); remove => Unsubscribe(UIEventType.LinkClicked, value); }
        public string ResolvedText => ReadText("ResolvedText");
        public bool RichText { get => Read("RichText").Integer != 0; set => Write("RichText", new() { Integer = value ? 1 : 0 }); }
        public void SetIcon(string name, TextureAsset texture) => WriteText("Icon." + name, texture.Handle.ToString());
        public string Text { get => ReadText("Text"); set => WriteText("Text", value); }
        public Vector4 Color { get => Properties.V4(Read("Color")); set => Write("Color", Properties.Value(value)); }
        public float FontSize { get => Read("FontSize").X; set => Write("FontSize", new() { X = value }); }
    }
    /// <summary>How a picture or control rounds its corners.</summary>
    public enum UICornerMode { Fixed, HalfHeight }

    /// <summary>A widget with a shaped background.</summary>
    public abstract class UIShapeWidget : UIWidget
    {
        /// <summary>Radii in reference pixels, clockwise from the top left.</summary>
        public Vector4 CornerRadius { get => Properties.V4(Read("CornerRadius")); set => Write("CornerRadius", Properties.Value(value)); }
        /// <summary>Use fixed radii or round the ends to half the height.</summary>
        public UICornerMode CornerMode { get => Enum.Parse<UICornerMode>(ReadText("CornerMode")); set => WriteText("CornerMode", value.ToString()); }
        /// <summary>Inside stroke width in reference pixels.</summary>
        public float BorderWidth { get => Read("BorderWidth").X; set => Write("BorderWidth", new() { X = value }); }
        /// <summary>Stroke colour and opacity in RGBA order.</summary>
        public Vector4 BorderColor { get => Properties.V4(Read("BorderColor")); set => Write("BorderColor", Properties.Value(value)); }
    }
    /// <summary>Blurs the screen behind one child.</summary>
    public sealed class UIBackgroundBlur : UIShapeWidget
    {
        internal override int ExpectedType => 9;
        public int BlurRadius { get => (int)Read("BlurRadius").Integer; set => Write("BlurRadius", new() { Integer = value }); }
    }

    /// <summary>A panel with an optional background and border.</summary>
    public sealed class UIPanel : UIShapeWidget
    {
        internal override int ExpectedType => 0;
    }
    public sealed class UIImage : UIShapeWidget
    {
        internal override int ExpectedType => 1;
        public string Texture { get => ReadText("Texture"); set => WriteText("Texture", value); }
        public SpriteAsset Sprite { get => new(AssetHandle.Parse(Texture)); set => Texture = value.Handle.ToString(); }
        public TextureAsset Image { get => new(AssetHandle.Parse(Texture)); set => Texture = value.Handle.ToString(); }
        public void Play(string name = "") => WriteText("PlaySprite", name);
        public event Action<string> SpriteEvent { add => Subscribe(UIEventType.SpriteEvent, value); remove => Unsubscribe(UIEventType.SpriteEvent, value); }
        public event Action<string> SpriteFinished { add => Subscribe(UIEventType.SpriteFinished, value); remove => Unsubscribe(UIEventType.SpriteFinished, value); }
        public string GamepadTexture { get => ReadText("GamepadTexture"); set => WriteText("GamepadTexture", value); }
        public Vector4 Color { get => Properties.V4(Read("Color")); set => Write("Color", Properties.Value(value)); }
        public Vector4 UVRect { get => Properties.V4(Read("UVRect")); set => Write("UVRect", Properties.Value(value)); }
    }
    public sealed class UIButton : UIShapeWidget
    {
        internal override int ExpectedType => 4;
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task ClickedAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen(h => Clicked += h, h => Clicked -= h, token);
        public event Action Clicked { add => Subscribe(UIEventType.Clicked, value); remove => Unsubscribe(UIEventType.Clicked, value); }
    }
    public sealed class UIToggle : UIShapeWidget
    {
        internal override int ExpectedType => 5;
        public bool IsOn { get => Read("IsOn").Integer != 0; set => Write("IsOn", new() { Integer = value ? 1 : 0 }); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task<bool> ChangedAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen<bool>(h => Changed += h, h => Changed -= h, token);
        public event Action<bool> Changed { add => Subscribe(UIEventType.Changed, value); remove => Unsubscribe(UIEventType.Changed, value); }
    }
    public sealed class UISlider : UIShapeWidget
    {
        internal override int ExpectedType => 6;
        public float Value { get => Read("Value").X; set => Write("Value", new() { X = value }); }
        public float Min { get => Read("Min").X; set => Write("Min", new() { X = value }); }
        public float Max { get => Read("Max").X; set => Write("Max", new() { X = value }); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task<float> ValueChangedAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen<float>(h => ValueChanged += h, h => ValueChanged -= h, token);
        public event Action<float> ValueChanged { add => Subscribe(UIEventType.Changed, value); remove => Unsubscribe(UIEventType.Changed, value); }
    }
    public abstract class UISelection : UIShapeWidget
    {
        public UIStyle? ItemStyle
        {
            get => AssetHandle.TryParse(ReadText("ItemStyle"), out var handle) ? new UIStyle(handle) : null;
            set => WriteText("ItemStyle", value?.Handle.ToString() ?? "");
        }
        public int SelectedIndex { get => (int)Read("SelectedIndex").Integer; set => Write("SelectedIndex", new() { Integer = value }); }
        public event Action<int> SelectionChanged { add => Subscribe(UIEventType.Changed, value); remove => Unsubscribe(UIEventType.Changed, value); }
        public Task<int> SelectionChangedAsync(CancellationToken token = default)
            => NextEvent.Listen<int>(h => SelectionChanged += h, h => SelectionChanged -= h, token);
    }
    public sealed class UITabs : UISelection
    {
        internal override int ExpectedType => 13;
        public int PageCount => (int)Read("ItemCount").Integer;
    }
    public abstract class UIItems : UISelection
    {
        public void SetItems(IReadOnlyList<UIItem> items)
        {
            ArgumentNullException.ThrowIfNull(items);
            WriteItems(items.Count, i => items[i]);
        }
        public void SetItems(params string[] items)
        {
            ArgumentNullException.ThrowIfNull(items);
            WriteItems(items.Length, i => new UIItem(items[i]));
        }
        private void WriteItems(int count, Func<int, UIItem> get)
        {
            Check();
            using var bytes = new System.IO.MemoryStream();
            using var output = new System.IO.BinaryWriter(bytes);
            void Field(string field)
            {
                ArgumentNullException.ThrowIfNull(field);
                if (field.Contains('\0')) throw new ArgumentException("Items cannot contain NUL.");
                var data = System.Text.Encoding.UTF8.GetBytes(field);
                output.Write(data.Length);
                output.Write(data);
            }
            output.Write(count);
            for (int i = 0; i < count; ++i)
            {
                UIItem item = get(i);
                Field(item.Text);
                Field(item.TextKey);
            }
            PropertyValue value = default;
            Properties.Check(Properties.Call(0, 0, this, "Items", true, ref value, bytes.ToArray()), "Items");
        }
        public float RowHeight { get => Read("RowHeight").X; set => Write("RowHeight", new() { X = value }); }
    }
    public sealed class UIDropdown : UIItems
    {
        internal override int ExpectedType => 11;
        public int ItemCount => (int)Read("ItemCount").Integer;
        public bool IsOpen => Read("IsOpen").Integer != 0;
        public void Open() => Write("Open", default);
        public void Close() => Write("Close", default);
    }
    public sealed class UIListView : UIItems
    {
        internal override int ExpectedType => 10;
        public int ItemCount { get => (int)Read("ItemCount").Integer; set => Write("ItemCount", new() { Integer = value }); }
        public UIAsset? ItemTemplate
        {
            get => AssetHandle.TryParse(ReadText("ItemTemplate"), out var id) ? new UIAsset(id) : null;
            set => WriteText("ItemTemplate", value?.Handle.ToString() ?? "");
        }
        public void ScrollTo(int index) => Write("ScrollTo", new() { Integer = index });
        public event Action<int, UIWidget> BindItem { add => Subscribe(UIEventType.BindItem, value); remove => Unsubscribe(UIEventType.BindItem, value); }
        public Task<(int, UIWidget)> BindItemAsync(CancellationToken token = default)
            => NextEvent.Pair<int, UIWidget>(h => BindItem += h, h => BindItem -= h, token);
        public Vector2 ScrollPosition { get => Properties.V2(Read("ScrollPosition")); set => Write("ScrollPosition", Properties.Value(value)); }
        public event Action<Vector2> Scrolled { add => Subscribe(UIEventType.Scrolled, value); remove => Unsubscribe(UIEventType.Scrolled, value); }
        public Task<Vector2> ScrolledAsync(CancellationToken token = default)
            => NextEvent.Listen<Vector2>(h => Scrolled += h, h => Scrolled -= h, token);
    }
    public sealed class UIProgressBar : UIShapeWidget
    {
        internal override int ExpectedType => 12;
        public UIFillDirection Direction { get => Enum.Parse<UIFillDirection>(ReadText("Direction")); set => WriteText("Direction", value.ToString()); }
        public Vector4 FillColor { get => Properties.V4(Read("FillColor")); set => Write("FillColor", Properties.Value(value)); }
        public float Value { get => Read("Value").X; set => Write("Value", new() { X = value }); }
        public float Min { get => Read("Min").X; set => Write("Min", new() { X = value }); }
        public float Max { get => Read("Max").X; set => Write("Max", new() { X = value }); }
        public event Action<float> ValueChanged { add => Subscribe(UIEventType.Changed, value); remove => Unsubscribe(UIEventType.Changed, value); }
        public Task<float> ValueChangedAsync(CancellationToken token = default)
            => NextEvent.Listen<float>(h => ValueChanged += h, h => ValueChanged -= h, token);
    }
    public sealed class UIScrollView : UIWidget
    {
        internal override int ExpectedType => 7;
        public Vector2 ScrollPosition { get => Properties.V2(Read("ScrollPosition")); set => Write("ScrollPosition", Properties.Value(value)); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task<Vector2> ScrolledAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen<Vector2>(h => Scrolled += h, h => Scrolled -= h, token);
        public event Action<Vector2> Scrolled { add => Subscribe(UIEventType.Changed, value); remove => Unsubscribe(UIEventType.Changed, value); }
    }
    public sealed class UIInputField : UIShapeWidget
    {
        internal override int ExpectedType => 8;
        public string Text { get => ReadText("Text"); set => WriteText("Text", value); }
        public string Placeholder { get => ReadText("Placeholder"); set => WriteText("Placeholder", value); }
        public int CharacterLimit { get => (int)Read("CharacterLimit").Integer; set => Write("CharacterLimit", new() { Integer = value }); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task<string> ChangedAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen<string>(h => Changed += h, h => Changed -= h, token);
        public event Action<string> Changed { add => Subscribe(UIEventType.Changed, value); remove => Unsubscribe(UIEventType.Changed, value); }
        /// <summary>Returns only the first matching event of a frame. Subscribe to the C# event when every signal counts.</summary>
        public System.Threading.Tasks.Task<string> SubmittedAsync(System.Threading.CancellationToken token = default)
            => NextEvent.Listen<string>(h => Submitted += h, h => Submitted -= h, token);
        public event Action<string> Submitted { add => Subscribe(UIEventType.Submitted, value); remove => Unsubscribe(UIEventType.Submitted, value); }
    }
}
