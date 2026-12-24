#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <WebView2.h>

#include <daemon_utils/auto_shutdown_service.h>
#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <string>

using ResultHandler = simpleipc::server::rpc_handler::result_handler;

static const UINT WM_RUN_TASK = WM_APP + 1;
static const int CANCELLED = -501;

static HWND dispatcher;
static DWORD mainThread;

static void post(std::function<void()> task) {
    auto* copy = new std::function<void()>(std::move(task));
    if (!PostMessageW(dispatcher, WM_RUN_TASK, 0, (LPARAM) copy))
        delete copy;
}

static std::wstring widen(std::string const& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), nullptr, 0);
    std::wstring r(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), &r[0], n);
    return r;
}

static std::string narrow(const wchar_t* s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
        return std::string();
    std::string r(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s, -1, &r[0], n, nullptr, nullptr);
    r.resize(n - 1);
    return r;
}

template <typename Interface, typename... Args>
class Callback : public Interface {
    LONG refs = 1;
    GUID id;
    std::function<void(Args...)> fn;

public:
    Callback(GUID const& id, std::function<void(Args...)> fn) : id(id), fn(std::move(fn)) {}
    virtual ~Callback() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, id)) {
            *out = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return InterlockedIncrement(&refs);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        LONG left = InterlockedDecrement(&refs);
        if (left == 0)
            delete this;
        return left;
    }

    HRESULT STDMETHODCALLTYPE Invoke(Args... args) override {
        fn(args...);
        return S_OK;
    }
};

static const GUID ENVIRONMENT_HANDLER = {0x4e8a3389, 0xc9d8, 0x4bd2, {0xb6, 0xb5, 0x12, 0x4f, 0xee, 0x6c, 0xc1, 0x4d}};
static const GUID CONTROLLER_HANDLER = {0x6c4819f3, 0xc9b7, 0x4260, {0x81, 0x27, 0xc9, 0xf5, 0xbd, 0xe7, 0xf6, 0x8c}};
static const GUID SCRIPT_HANDLER = {0xb99369f3, 0x9b11, 0x47b5, {0xbc, 0x6f, 0x8e, 0x78, 0x95, 0xfc, 0xea, 0x17}};
static const GUID NAVIGATION_HANDLER = {0x9adbe429, 0xf36d, 0x432b, {0x9d, 0xdc, 0xf8, 0x88, 0x1f, 0xbd, 0x76, 0xe3}};
static const GUID MESSAGE_HANDLER = {0x57213f19, 0x00e6, 0x49fa, {0x8e, 0x07, 0x89, 0x8e, 0xa0, 0x1e, 0xcb, 0xd2}};

static const wchar_t* BRIDGE = LR"JS(
(function() {
    function send(text) { window.chrome.webview.postMessage(text); }
    if (!window.webkit) window.webkit = {};
    if (!window.webkit.messageHandlers) window.webkit.messageHandlers = {};
    var handlers = window.webkit.messageHandlers;
    handlers.Property = { postMessage: function(props) { send("P" + props); } };
    handlers.FinalNext = { postMessage: function() { send("N"); } };
    handlers.FinalBack = { postMessage: function() { send("B"); } };
})();
)JS";

typedef HRESULT (STDAPICALLTYPE *CreateEnvironment)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
        ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

struct LoginWindow {
    HWND window = nullptr;
    ICoreWebView2Controller* controller = nullptr;
    ICoreWebView2* view = nullptr;
    ResultHandler handler;
    std::wstring url;
    std::string endPrefix;
    nlohmann::json properties = nlohmann::json::object();
    bool finished = false;

    void finish(bool success, std::string const& error = "Operation cancelled by user") {
        if (finished)
            return;
        finished = true;
        if (!endPrefix.empty()) {
            post([window = window]() {
                DestroyWindow(window);
                PostQuitMessage(0);
            });
            return;
        }
        if (success)
            handler(simpleipc::rpc_json_result::response({{"properties", properties}}));
        else
            handler(simpleipc::rpc_json_result::error(CANCELLED, error));
        post([window = window]() { DestroyWindow(window); });
    }

    void fail(std::string const& what) {
        MessageBoxW(window, widen(what).c_str(), L"Microsoft Account Sign-In", MB_ICONERROR);
        finish(false, what);
    }

    void resize() {
        if (!controller)
            return;
        RECT bounds;
        GetClientRect(window, &bounds);
        controller->put_Bounds(bounds);
    }
};

using LoginPtr = std::shared_ptr<LoginWindow>;

static LRESULT CALLBACK loginProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* holder = (LoginPtr*) GetWindowLongPtrW(window, GWLP_USERDATA);
    if (holder && message == WM_SIZE) {
        (*holder)->resize();
        return 0;
    }
    if (holder && message == WM_CLOSE) {
        (*holder)->finish(false);
        return 0;
    }
    if (holder && message == WM_NCDESTROY) {
        LoginPtr login = *holder;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        delete holder;
        if (login->view)
            login->view->Release();
        if (login->controller) {
            login->controller->Close();
            login->controller->Release();
        }
        login->view = nullptr;
        login->controller = nullptr;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

static void onMessage(LoginPtr const& login, ICoreWebView2WebMessageReceivedEventArgs* args) {
    LPWSTR raw = nullptr;
    if (FAILED(args->TryGetWebMessageAsString(&raw)) || !raw)
        return;
    std::string text = narrow(raw);
    CoTaskMemFree(raw);
    if (text.empty())
        return;
    if (text[0] == 'P') {
        auto props = nlohmann::json::parse(text.substr(1), nullptr, false);
        if (!props.is_object())
            return;
        for (auto it = props.begin(); it != props.end(); ++it)
            login->properties[it.key()] = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
    } else if (text == "N") {
        login->finish(true);
    } else if (text == "B") {
        login->finish(false);
    }
}

static void onController(LoginPtr const& login, HRESULT result, ICoreWebView2Controller* controller) {
    if (login->finished)
        return;
    if (FAILED(result) || !controller) {
        login->fail("Could not create the WebView2 control");
        return;
    }
    controller->AddRef();
    login->controller = controller;
    if (FAILED(controller->get_CoreWebView2(&login->view)) || !login->view) {
        login->fail("Could not access the WebView2 view");
        return;
    }
    login->resize();

    EventRegistrationToken token;
    if (!login->endPrefix.empty()) {
        auto* navigation = new Callback<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2*,
                ICoreWebView2NavigationStartingEventArgs*>(NAVIGATION_HANDLER,
                [login](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) {
                    LPWSTR raw = nullptr;
                    if (FAILED(args->get_Uri(&raw)) || !raw)
                        return;
                    std::string uri = narrow(raw);
                    CoTaskMemFree(raw);
                    if (uri.rfind(login->endPrefix, 0) != 0)
                        return;
                    args->put_Cancel(TRUE);
                    DWORD written;
                    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), uri.data(), (DWORD) uri.size(), &written, nullptr);
                    login->finish(true);
                });
        login->view->add_NavigationStarting(navigation, &token);
        navigation->Release();
        login->view->Navigate(login->url.c_str());
        return;
    }
    auto* messages = new Callback<ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2*,
            ICoreWebView2WebMessageReceivedEventArgs*>(MESSAGE_HANDLER,
            [login](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) { onMessage(login, args); });
    login->view->add_WebMessageReceived(messages, &token);
    messages->Release();

    login->view->CallDevToolsProtocolMethod(L"Network.clearBrowserCookies", L"{}", nullptr);

    auto* script = new Callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler, HRESULT, LPCWSTR>(
            SCRIPT_HANDLER, [login](HRESULT, LPCWSTR) {
                if (login->view)
                    login->view->Navigate(login->url.c_str());
            });
    login->view->AddScriptToExecuteOnDocumentCreated(BRIDGE, script);
    script->Release();
}

static void openBrowser(std::string const& url, ResultHandler const& handler, std::string const& endPrefix = std::string()) {
    auto login = std::make_shared<LoginWindow>();
    login->handler = handler;
    login->url = widen(url);
    login->endPrefix = endPrefix;
    login->window = CreateWindowExW(0, L"MsaLogin", L"Microsoft Account Sign-In", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 500, 700, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(login->window, GWLP_USERDATA, (LONG_PTR) new LoginPtr(login));
    ShowWindow(login->window, SW_SHOW);
    SetForegroundWindow(login->window);

    HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
    auto create = loader ? (CreateEnvironment) (void*) GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions") : nullptr;
    if (!create) {
        login->fail("WebView2Loader.dll is missing");
        return;
    }
    wchar_t local[MAX_PATH] = L".";
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    std::wstring data = std::wstring(local) + L"\\mcpelauncher\\webview2";

    auto* environment = new Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT,
            ICoreWebView2Environment*>(ENVIRONMENT_HANDLER, [login](HRESULT result, ICoreWebView2Environment* env) {
                if (login->finished)
                    return;
                if (FAILED(result) || !env) {
                    login->fail("Microsoft Edge WebView2 Runtime is not available");
                    return;
                }
                auto* controller = new Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT,
                        ICoreWebView2Controller*>(CONTROLLER_HANDLER,
                        [login](HRESULT r, ICoreWebView2Controller* c) { onController(login, r, c); });
                env->CreateCoreWebView2Controller(login->window, controller);
                controller->Release();
            });
    HRESULT started = create(nullptr, data.c_str(), nullptr, environment);
    environment->Release();
    if (FAILED(started))
        login->fail("Microsoft Edge WebView2 Runtime is not available");
}

static void pickAccount(nlohmann::json const& accounts, ResultHandler const& handler) {
    for (auto const& account : accounts) {
        std::wstring text = L"Sign in as " + widen(account.value("username", "")) +
                L"?\n\nYes: use this account\nNo: show another account";
        int choice = MessageBoxW(nullptr, text.c_str(), L"Microsoft Account", MB_YESNOCANCEL | MB_SETFOREGROUND);
        if (choice == IDYES) {
            handler(simpleipc::rpc_json_result::response({{"cid", account.value("cid", "")}}));
            return;
        }
        if (choice != IDNO) {
            handler(simpleipc::rpc_json_result::error(CANCELLED, "Operation cancelled by user"));
            return;
        }
    }
    handler(simpleipc::rpc_json_result::response({{"add_account", true}}));
}

class UiService : public daemon_utils::auto_shutdown_service {
protected:
    void request_stop() override {
        PostThreadMessageW(mainThread, WM_QUIT, 0, 0);
        daemon_utils::auto_shutdown_service::request_stop();
    }

public:
    UiService(std::string const& path, daemon_utils::shutdown_policy policy) : auto_shutdown_service(path, policy) {
        add_handler_async("msa/ui/pick_account",
                [](simpleipc::connection&, std::string const&, nlohmann::json const& data,
                        ResultHandler const& handler) {
                    auto accounts = data.value("accounts", nlohmann::json::array());
                    post([accounts, handler]() { pickAccount(accounts, handler); });
                });
        add_handler_async("msa/ui/open_browser",
                [](simpleipc::connection&, std::string const&, nlohmann::json const& data,
                        ResultHandler const& handler) {
                    std::string url = data.value("url", "");
                    post([url, handler]() { openBrowser(url, handler); });
                });
        add_handler("msa/ui/exit",
                [this](simpleipc::connection&, std::string const&, nlohmann::json const&) {
                    request_stop();
                    return simpleipc::rpc_json_result::response(nullptr);
                });
    }
};

static LRESULT CALLBACK dispatchProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_RUN_TASK) {
        std::unique_ptr<std::function<void()>> task((std::function<void()>*) lparam);
        (*task)();
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int main(int argc, char** argv) {
    std::string path;
    bool autoExit = false;
    bool xal = argc == 4 && std::string(argv[1]) == "--xal";
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "-p" && i + 1 < argc)
            path = argv[++i];
        else if (arg == "-m" && i + 1 < argc)
            i++;
        else if (arg == "-x")
            autoExit = true;
    }
    if (!xal && path.empty())
        return 1;

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return 1;
    mainThread = GetCurrentThreadId();

    WNDCLASSW classes = {};
    classes.hInstance = GetModuleHandleW(nullptr);
    classes.lpfnWndProc = dispatchProc;
    classes.lpszClassName = L"MsaDispatcher";
    RegisterClassW(&classes);
    classes.lpfnWndProc = loginProc;
    classes.lpszClassName = L"MsaLogin";
    classes.hCursor = LoadCursorW(nullptr, (LPCWSTR) IDC_ARROW);
    RegisterClassW(&classes);
    dispatcher = CreateWindowExW(0, L"MsaDispatcher", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
            classes.hInstance, nullptr);

    if (xal) {
        openBrowser(argv[2], ResultHandler(), argv[3]);
        MSG loop;
        while (GetMessageW(&loop, nullptr, 0, 0) > 0) {
            TranslateMessage(&loop);
            DispatchMessageW(&loop);
        }
        CoUninitialize();
        return 0;
    }

    UiService service(path, autoExit ? daemon_utils::shutdown_policy::no_connections
                                     : daemon_utils::shutdown_policy::never);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    CoUninitialize();
    return 0;
}
