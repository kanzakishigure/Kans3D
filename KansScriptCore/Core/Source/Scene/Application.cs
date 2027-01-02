using System;
using System.Text;

namespace Kans;

public static unsafe class Application
{
    public static bool IsEditor => Scene.Call(SceneOp.IsEditor) != 0;

    public static void Quit() => Scene.Call(SceneOp.Quit);

    public static unsafe string UserDataPath
    {
        get
        {
            int length = checked((int)Scene.Call(SceneOp.UserDataPath));
            if (length == 0) throw new InvalidOperationException("No project data folder is available.");
            var bytes = new byte[length];
            fixed (byte* buffer = bytes)
                if (Scene.Call(SceneOp.UserDataPath, data: buffer, size: length) != (ulong)length)
                    throw new InvalidOperationException("Cannot create the project data folder.");
            return Encoding.UTF8.GetString(bytes);
        }
    }
}
