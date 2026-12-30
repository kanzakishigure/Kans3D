#include "Picker.h"
#ifdef _WIN32
#include "WindowsPicker.h"
#include <future>
#include <thread>
#include <wrl/client.h>
#else
#include <gio/gio.h>
#endif

namespace Kans
{
    namespace fs = std::filesystem;
#ifdef _WIN32
    static std::optional<fs::path> Choose(const fs::path&      initial,
                                          const std::string&   title,
                                          const std::string&   extension,
                                          std::string&         error,
                                          HWND                 owner,
                                          const PresentPicker& present)
    {
        using Microsoft::WRL::ComPtr;
        error.clear();
        auto fail = [&](HRESULT code) -> std::optional<fs::path> {
            if (code != HRESULT_FROM_WIN32(ERROR_CANCELLED))
                error = title + ": " + std::system_category().message(code);
            return {};
        };
        auto hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        if (FAILED(hr))
            return fail(hr);
        struct Apartment
        {
            ~Apartment() { CoUninitialize(); }
        } apartment;
        ComPtr<IFileOpenDialog> dialog;
        hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
        if (FAILED(hr))
            return fail(hr);
        DWORD flags = 0;
        if (FAILED(hr = dialog->GetOptions(&flags)))
            return fail(hr);
        flags |= FOS_NOCHANGEDIR | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT;
        flags |= extension.empty() ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST;
        if (FAILED(hr = dialog->SetOptions(flags)))
            return fail(hr);
        auto label = fs::u8path(title).wstring();
        if (FAILED(hr = dialog->SetTitle(label.c_str())))
            return fail(hr);
        if (!extension.empty())
        {
            auto              pattern = fs::u8path("*" + extension).wstring();
            COMDLG_FILTERSPEC filter {label.c_str(), pattern.c_str()};
            if (FAILED(hr = dialog->SetFileTypes(1, &filter)))
                return fail(hr);
        }
        std::error_code ec;
        if (fs::is_directory(initial, ec))
        {
            ComPtr<IShellItem> folder;
            if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr, IID_PPV_ARGS(&folder))))
                dialog->SetFolder(folder.Get());
        }
        ComPtr<IShellItem> selected;
        if (FAILED(hr = present(dialog.Get(), owner, &selected)))
            return fail(hr);
        PWSTR name = nullptr;
        if (FAILED(hr = selected->GetDisplayName(SIGDN_FILESYSPATH, &name)))
            return fail(hr);
        fs::path result(name);
        CoTaskMemFree(name);
        return result;
    }

    std::optional<fs::path> PickOnSTA(const fs::path&      initial,
                                      const std::string&   title,
                                      const std::string&   extension,
                                      std::string&         error,
                                      const PresentPicker& present)
    {
        // Audio may already own the editor thread's COM apartment. Shell
        // objects, including the result, stay on the chooser's STA.
        HWND owner = GetActiveWindow();
        try
        {
            std::packaged_task<std::optional<fs::path>()> choose(
                [&] { return Choose(initial, title, extension, error, owner, present); });
            auto        result = choose.get_future();
            std::thread worker(std::move(choose));
            HANDLE      handle = worker.native_handle();
            // Show disables its owner and sends it synchronous messages.
            // Dispatch those without recursively running the editor's input loop.
            while (MsgWaitForMultipleObjects(1, &handle, FALSE, INFINITE, QS_SENDMESSAGE) == WAIT_OBJECT_0 + 1)
            {
                MSG message;
                PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            }
            worker.join();
            return result.get();
        }
        catch (const std::exception& failure)
        {
            error = title + ": " + failure.what();
            return {};
        }
    }

    std::optional<fs::path>
    PickPath(const fs::path& initial, const std::string& title, const std::string& extension, std::string& error)
    {
        return PickOnSTA(initial, title, extension, error, [](IFileOpenDialog* dialog, HWND owner, IShellItem** item) {
            HRESULT status = dialog->Show(owner);
            return FAILED(status) ? status : dialog->GetResult(item);
        });
    }
#else
    namespace
    {
        struct Request
        {
            std::string             Path, Error;
            std::optional<fs::path> File;
            bool                    Done = false;
        };
        void Response(GDBusConnection*,
                      const gchar*,
                      const gchar* path,
                      const gchar*,
                      const gchar*,
                      GVariant* params,
                      gpointer  context)
        {
            auto& request = *static_cast<Request*>(context);
            if (request.Path != path)
                return;
            request.Done = true;
            guint32   code;
            GVariant* values;
            g_variant_get(params, "(u@a{sv})", &code, &values);
            if (code == 0)
            {
                const gchar** uris = nullptr;
                if (g_variant_lookup(values, "uris", "^a&s", &uris) && uris[0])
                {
                    auto name = g_filename_from_uri(uris[0], nullptr, nullptr);
                    if (name)
                        request.File = fs::path(name);
                    g_free(name);
                }
                g_free(uris);
                if (!request.File)
                    request.Error = "Choose a local file or folder.";
            }
            else if (code != 1)
                request.Error = "The file chooser failed.";
            g_variant_unref(values);
        }
    } // namespace
    std::optional<fs::path>
    PickPath(const fs::path& initial, const std::string& title, const std::string& extension, std::string& error)
    {
        error.clear();
        GError* problem = nullptr;
        auto    bus     = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &problem);
        Request request;
        if (bus)
        {
            const char*     service      = "org.freedesktop.portal.Desktop";
            auto            subscription = g_dbus_connection_signal_subscribe(bus,
                                                                              service,
                                                                              "org.freedesktop.portal.Request",
                                                                              "Response",
                                                                              nullptr,
                                                                              nullptr,
                                                                              G_DBUS_SIGNAL_FLAGS_NONE,
                                                                              Response,
                                                                              &request,
                                                                              nullptr);
            GVariantBuilder options;
            g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
            g_variant_builder_add(&options, "{sv}", "directory", g_variant_new_boolean(extension.empty()));
            if (!initial.empty())
                g_variant_builder_add(&options, "{sv}", "current_folder", g_variant_new_bytestring(initial.c_str()));
            if (!extension.empty())
            {
                GVariantBuilder filters;
                g_variant_builder_init(&filters, G_VARIANT_TYPE("a(sa(us))"));
                g_variant_builder_add_parsed(
                    &filters, "(%s, [(uint32 0, %s)])", title.c_str(), ("*" + extension).c_str());
                g_variant_builder_add(&options, "{sv}", "filters", g_variant_builder_end(&filters));
            }
            auto reply = g_dbus_connection_call_sync(bus,
                                                     service,
                                                     "/org/freedesktop/portal/desktop",
                                                     "org.freedesktop.portal.FileChooser",
                                                     "OpenFile",
                                                     g_variant_new("(ssa{sv})", "", title.c_str(), &options),
                                                     G_VARIANT_TYPE("(o)"),
                                                     G_DBUS_CALL_FLAGS_NONE,
                                                     -1,
                                                     nullptr,
                                                     &problem);
            if (reply)
            {
                const char* path;
                g_variant_get(reply, "(&o)", &path);
                request.Path = path;
                g_variant_unref(reply);
                while (!request.Done && !g_dbus_connection_is_closed(bus))
                    g_main_context_iteration(nullptr, true);
                if (!request.Done)
                    request.Error = "Lost contact with the file chooser.";
            }
            g_dbus_connection_signal_unsubscribe(bus, subscription);
            g_object_unref(bus);
        }
        error = problem ? problem->message : request.Error;
        g_clear_error(&problem);
        return request.File;
    }
#endif
} // namespace Kans
