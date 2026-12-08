#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif

#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <propidl.h>
#include <shellapi.h>
#include <commdlg.h>
#include <string>
#include <vector>

typedef void* MY_DPI_AWARENESS_CONTEXT;
#define MY_DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((MY_DPI_AWARENESS_CONTEXT)(intptr_t)-4)

template <class T> void SafeRelease(T** ppT) {
    if (*ppT) {
        (*ppT)->Release();
        *ppT = nullptr;
    }
}

ID2D1Factory* g_pD2DFactory = nullptr;
IWICImagingFactory* g_pWICFactory = nullptr;
ID2D1HwndRenderTarget* g_pRenderTarget = nullptr;
ID2D1Bitmap* g_pBitmap = nullptr;

IDWriteFactory* g_pDWriteFactory = nullptr;
IDWriteTextFormat* g_pTextFormat = nullptr;
ID2D1SolidColorBrush* g_pWhiteBrush = nullptr;
ID2D1SolidColorBrush* g_pBlackBrush = nullptr;

float g_zoom = 1.0f;
float g_panX = 0.0f;
float g_panY = 0.0f;
bool g_isPanning = false;
POINT g_lastMousePos;

bool g_pixelated = false;

bool g_isFullscreen = false;
WINDOWPLACEMENT g_prevWindowPlacement = { sizeof(WINDOWPLACEMENT) };

bool g_isAnimated = false;
std::vector<ID2D1Bitmap*> g_animFrames;
std::vector<int> g_animDelaysMs;
size_t g_animFrameIndex = 0;

std::wstring g_overlayText;
DWORD g_overlayShowTime = 0;
float g_overlayOpacity = 0.0f;

const int g_minClientSize = 256;

HINSTANCE g_hInstance = nullptr;
const wchar_t* g_wndClassName = L"Images";

void ShowOverlayText(HWND hWnd, const std::wstring& text) {
    g_overlayText = text;
    g_overlayShowTime = GetTickCount();
    SetTimer(hWnd, 1, 16, nullptr);
    InvalidateRect(hWnd, nullptr, FALSE);
}

void EnableDpiAwareness() {
    HMODULE hUser32 = LoadLibraryW(L"user32.dll");
    if (hUser32) {
        typedef BOOL(WINAPI* SetProcessDpiAwarenessContextFn)(MY_DPI_AWARENESS_CONTEXT);
        auto pSetCtx = (SetProcessDpiAwarenessContextFn)GetProcAddress(hUser32, "SetProcessDpiAwarenessContext");
        if (pSetCtx && pSetCtx(MY_DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            FreeLibrary(hUser32);
            return;
        }
        FreeLibrary(hUser32);
    }

    HMODULE hShcore = LoadLibraryW(L"shcore.dll");
    if (hShcore) {
        typedef HRESULT(WINAPI* SetProcessDpiAwarenessFn)(int);
        auto pSetAwareness = (SetProcessDpiAwarenessFn)GetProcAddress(hShcore, "SetProcessDpiAwareness");
        if (pSetAwareness) {
            pSetAwareness(2);
            FreeLibrary(hShcore);
            return;
        }
        FreeLibrary(hShcore);
    }

    SetProcessDPIAware();
}

SIZE ComputeDefaultClientSize(D2D1_SIZE_F imgSize) {
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    float maxW = screenW * 0.75f;
    float maxH = screenH * 0.75f;

    float scale = 1.0f;
    if (imgSize.width > maxW || imgSize.height > maxH) {
        float scaleX = maxW / imgSize.width;
        float scaleY = maxH / imgSize.height;
        scale = (scaleX < scaleY) ? scaleX : scaleY;
    }

    float targetW = imgSize.width * scale;
    float targetH = imgSize.height * scale;

    if (targetW < g_minClientSize || targetH < g_minClientSize) {
        float scaleUpX = g_minClientSize / targetW;
        float scaleUpY = g_minClientSize / targetH;
        float scaleUp = (scaleUpX > scaleUpY) ? scaleUpX : scaleUpY;
        targetW *= scaleUp;
        targetH *= scaleUp;
    }

    SIZE result;
    result.cx = (int)targetW;
    result.cy = (int)targetH;
    return result;
}

std::wstring BuildLoadFailureMessage(const std::wstring& path) {
    return L"Could not load this image:\n\n" + path +
           L"\n\nThe file may be missing, corrupted, or missing an extension.";
}

void LoadImageFromPath(HWND hWnd, const std::wstring& path, const std::wstring& customTitle = L"");

ID2D1Bitmap* GetCurrentDisplayBitmap() {
    if (g_isAnimated && !g_animFrames.empty() && g_animFrameIndex < g_animFrames.size()) {
        return g_animFrames[g_animFrameIndex];
    }
    return g_pBitmap;
}

void ClearAnimationFrames(HWND hWnd) {
    for (ID2D1Bitmap* frame : g_animFrames) {
        if (frame) frame->Release();
    }
    g_animFrames.clear();
    g_animDelaysMs.clear();
    g_animFrameIndex = 0;
    g_isAnimated = false;
    if (hWnd) KillTimer(hWnd, 2);
}

void ToggleFullscreen(HWND hWnd) {
    DWORD dwStyle = (DWORD)GetWindowLongPtrW(hWnd, GWL_STYLE);
    if (!g_isFullscreen) {
        MONITORINFO mi = { sizeof(mi) };
        if (GetWindowPlacement(hWnd, &g_prevWindowPlacement) &&
            GetMonitorInfoW(MonitorFromWindow(hWnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLongPtrW(hWnd, GWL_STYLE, dwStyle & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hWnd, HWND_TOP,
                mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left,
                mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g_isFullscreen = true;
        }
    } else {
        SetWindowLongPtrW(hWnd, GWL_STYLE, dwStyle | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hWnd, &g_prevWindowPlacement);
        SetWindowPos(hWnd, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_isFullscreen = false;
    }
}

void OpenImageDialog(HWND hWnd) {
    wchar_t szFile[MAX_PATH] = L"";

    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hWnd;
    ofn.lpstrFile = szFile;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrFilter =
        L"Image Files (PNG, JPG, WebP, HEIC, AVIF)\0*.png;*.jpg;*.jpeg;*.webp;*.heic;*.heif;*.avif\0"
        L"All Files\0*.*\0\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;

    if (GetOpenFileNameW(&ofn)) {
        LoadImageFromPath(hWnd, szFile);
    }
}

void ResizeWindowToClientSize(HWND hWnd, SIZE clientSize) {
    RECT rect = { 0, 0, clientSize.cx, clientSize.cy };
    DWORD dwStyle = (DWORD)GetWindowLongPtrW(hWnd, GWL_STYLE);
    AdjustWindowRect(&rect, dwStyle, FALSE);
    SetWindowPos(hWnd, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top, SWP_NOMOVE | SWP_NOZORDER);
}

bool LoadAnimatedGifFrames(HWND hWnd, IWICBitmapDecoder* pDecoder, const std::wstring& path, const std::wstring& customTitle) {
    if (!g_pRenderTarget) {
        RECT rc; GetClientRect(hWnd, &rc);
        D2D1_SIZE_U rtSize = D2D1::SizeU(rc.right - rc.left, rc.bottom - rc.top);
        HRESULT rtHr = g_pD2DFactory->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96.0f, 96.0f),
            D2D1::HwndRenderTargetProperties(hWnd, rtSize),
            &g_pRenderTarget);
        if (SUCCEEDED(rtHr) && g_pRenderTarget) {
            g_pRenderTarget->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &g_pWhiteBrush);
            g_pRenderTarget->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Black), &g_pBlackBrush);
        } else {
            MessageBoxW(hWnd, L"Failed to create the Direct2D rendering surface.\nImages cannot be displayed.",
                L"Rendering Error", MB_OK | MB_ICONERROR);
            return false;
        }
    }

    UINT frameCount = 0;
    pDecoder->GetFrameCount(&frameCount);
    if (frameCount == 0) return false;

    UINT canvasW = 0, canvasH = 0;
    bool canvasSizeKnown = false;
    IWICMetadataQueryReader* pGlobalReader = nullptr;
    if (SUCCEEDED(pDecoder->GetMetadataQueryReader(&pGlobalReader)) && pGlobalReader) {
        PROPVARIANT var;
        PropVariantInit(&var);
        if (SUCCEEDED(pGlobalReader->GetMetadataByName(L"/logscrdesc/Width", &var)) && var.vt == VT_UI2) canvasW = var.uiVal;
        PropVariantClear(&var);
        PropVariantInit(&var);
        if (SUCCEEDED(pGlobalReader->GetMetadataByName(L"/logscrdesc/Height", &var)) && var.vt == VT_UI2) canvasH = var.uiVal;
        PropVariantClear(&var);
        pGlobalReader->Release();
        canvasSizeKnown = (canvasW > 0 && canvasH > 0);
    }

    ID2D1BitmapRenderTarget* pCanvasTarget = nullptr;
    std::vector<ID2D1Bitmap*> newFrames;
    std::vector<int> newDelays;
    UINT prevLeft = 0, prevTop = 0, prevW = 0, prevH = 0;
    BYTE prevDisposal = 0;

    for (UINT i = 0; i < frameCount; i++) {
        IWICBitmapFrameDecode* pFrame = nullptr;
        if (FAILED(pDecoder->GetFrame(i, &pFrame)) || !pFrame) continue;

        IWICFormatConverter* pFrameConverter = nullptr;
        HRESULT hr = g_pWICFactory->CreateFormatConverter(&pFrameConverter);
        if (SUCCEEDED(hr)) hr = pFrameConverter->Initialize(pFrame, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.f, WICBitmapPaletteTypeMedianCut);

        UINT frameW = 0, frameH = 0;
        if (SUCCEEDED(hr)) pFrame->GetSize(&frameW, &frameH);

        UINT left = 0, top = 0;
        int delayMs = 100;
        BYTE disposal = 0;

        IWICMetadataQueryReader* pFrameReader = nullptr;
        if (SUCCEEDED(pFrame->GetMetadataQueryReader(&pFrameReader)) && pFrameReader) {
            PROPVARIANT var;
            PropVariantInit(&var);
            if (SUCCEEDED(pFrameReader->GetMetadataByName(L"/imgdesc/Left", &var)) && var.vt == VT_UI2) left = var.uiVal;
            PropVariantClear(&var);
            PropVariantInit(&var);
            if (SUCCEEDED(pFrameReader->GetMetadataByName(L"/imgdesc/Top", &var)) && var.vt == VT_UI2) top = var.uiVal;
            PropVariantClear(&var);
            PropVariantInit(&var);
            if (SUCCEEDED(pFrameReader->GetMetadataByName(L"/grctlext/Delay", &var)) && var.vt == VT_UI2) {
                delayMs = var.uiVal * 10;
            }
            PropVariantClear(&var);
            PropVariantInit(&var);
            if (SUCCEEDED(pFrameReader->GetMetadataByName(L"/grctlext/Disposal", &var)) && var.vt == VT_UI1) {
                disposal = var.bVal;
            }
            PropVariantClear(&var);
            pFrameReader->Release();
        }
        if (delayMs <= 0) delayMs = 100;

        if (!canvasSizeKnown) {
            canvasW = frameW;
            canvasH = frameH;
            canvasSizeKnown = (canvasW > 0 && canvasH > 0);
        }

        if (!pCanvasTarget && canvasSizeKnown) {
            g_pRenderTarget->CreateCompatibleRenderTarget(D2D1::SizeF((float)canvasW, (float)canvasH), &pCanvasTarget);
            if (pCanvasTarget) {
                pCanvasTarget->BeginDraw();
                pCanvasTarget->Clear(D2D1::ColorF(0, 0, 0, 0));
                pCanvasTarget->EndDraw();
            }
        }

        if (SUCCEEDED(hr) && pCanvasTarget) {
            ID2D1Bitmap* pFrameBitmap = nullptr;
            hr = g_pRenderTarget->CreateBitmapFromWicBitmap(pFrameConverter, nullptr, &pFrameBitmap);
            if (SUCCEEDED(hr) && pFrameBitmap) {
                pCanvasTarget->BeginDraw();

                if (i > 0 && prevDisposal == 2) {
                    D2D1_RECT_F clearRect = D2D1::RectF((float)prevLeft, (float)prevTop, (float)(prevLeft + prevW), (float)(prevTop + prevH));
                    pCanvasTarget->PushAxisAlignedClip(clearRect, D2D1_ANTIALIAS_MODE_ALIASED);
                    pCanvasTarget->Clear(D2D1::ColorF(0, 0, 0, 0));
                    pCanvasTarget->PopAxisAlignedClip();
                }

                pCanvasTarget->DrawBitmap(pFrameBitmap,
                    D2D1::RectF((float)left, (float)top, (float)(left + frameW), (float)(top + frameH)));
                pCanvasTarget->EndDraw();
                pFrameBitmap->Release();

                D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                ID2D1Bitmap* pFrameCopy = nullptr;
                if (SUCCEEDED(g_pRenderTarget->CreateBitmap(D2D1::SizeU(canvasW, canvasH), nullptr, 0, bp, &pFrameCopy)) && pFrameCopy) {
                    pFrameCopy->CopyFromRenderTarget(nullptr, pCanvasTarget, nullptr);
                    newFrames.push_back(pFrameCopy);
                    newDelays.push_back(delayMs);
                }
            }
        }

        prevLeft = left; prevTop = top; prevW = frameW; prevH = frameH; prevDisposal = disposal;

        SafeRelease(&pFrameConverter);
        pFrame->Release();
    }

    if (pCanvasTarget) pCanvasTarget->Release();

    if (newFrames.empty()) return false;

    ClearAnimationFrames(hWnd);
    SafeRelease(&g_pBitmap);
    g_animFrames = newFrames;
    g_animDelaysMs = newDelays;
    g_animFrameIndex = 0;
    g_isAnimated = true;

    g_zoom = 1.0f;
    g_panX = 0.0f;
    g_panY = 0.0f;
    g_isPanning = false;
    g_overlayOpacity = 0.0f;

    if (!g_isFullscreen) {
        SIZE clientSize = ComputeDefaultClientSize(D2D1::SizeF((float)canvasW, (float)canvasH));
        ResizeWindowToClientSize(hWnd, clientSize);
    }
    if (g_pRenderTarget) {
        RECT clientRect; GetClientRect(hWnd, &clientRect);
        g_pRenderTarget->Resize(D2D1::SizeU(clientRect.right - clientRect.left, clientRect.bottom - clientRect.top));
    }

    std::wstring resSuffix = L" - " + std::to_wstring((int)canvasW) + L"x" + std::to_wstring((int)canvasH);
    if (!customTitle.empty()) {
        SetWindowTextW(hWnd, customTitle.c_str());
    } else {
        wchar_t fullPath[MAX_PATH];
        GetFullPathNameW(path.c_str(), MAX_PATH, fullPath, nullptr);
        SetWindowTextW(hWnd, (std::wstring(fullPath) + resSuffix).c_str());
    }

    SetTimer(hWnd, 2, (UINT)g_animDelaysMs[0], nullptr);
    InvalidateRect(hWnd, nullptr, FALSE);
    return true;
}

void LoadImageFromPath(HWND hWnd, const std::wstring& path, const std::wstring& customTitle) {
    IWICBitmapDecoder* pDecoder = nullptr;
    IWICBitmapFrameDecode* pSource = nullptr;
    IWICFormatConverter* pConverter = nullptr;
    ID2D1Bitmap* pNewBitmap = nullptr;

    HRESULT hr = g_pWICFactory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &pDecoder);

    if (SUCCEEDED(hr) && pDecoder) {
        GUID containerFormat = {};
        UINT gifFrameCount = 0;
        pDecoder->GetContainerFormat(&containerFormat);
        pDecoder->GetFrameCount(&gifFrameCount);
        if (IsEqualGUID(containerFormat, GUID_ContainerFormatGif) && gifFrameCount > 1) {
            bool ok = LoadAnimatedGifFrames(hWnd, pDecoder, path, customTitle);
            SafeRelease(&pDecoder);
            if (!ok) {
                std::wstring msg = BuildLoadFailureMessage(path);
                MessageBoxW(hWnd, msg.c_str(), L"Image Load Failed", MB_OK | MB_ICONERROR);
            }
            return;
        }
    }

    if (SUCCEEDED(hr)) hr = pDecoder->GetFrame(0, &pSource);

    if (SUCCEEDED(hr)) hr = g_pWICFactory->CreateFormatConverter(&pConverter);
    if (SUCCEEDED(hr)) hr = pConverter->Initialize(pSource, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.f, WICBitmapPaletteTypeMedianCut);

    if (SUCCEEDED(hr) && !g_pRenderTarget) {
        RECT rc; GetClientRect(hWnd, &rc);
        D2D1_SIZE_U size = D2D1::SizeU(rc.right - rc.left, rc.bottom - rc.top);

        hr = g_pD2DFactory->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96.0f, 96.0f),
            D2D1::HwndRenderTargetProperties(hWnd, size),
            &g_pRenderTarget
        );

        if (SUCCEEDED(hr) && g_pRenderTarget) {
            g_pRenderTarget->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &g_pWhiteBrush);
            g_pRenderTarget->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Black), &g_pBlackBrush);
        } else {
            MessageBoxW(hWnd, L"Failed to create the Direct2D rendering surface.\nImages cannot be displayed.",
                L"Rendering Error", MB_OK | MB_ICONERROR);
        }
    }

    if (SUCCEEDED(hr) && g_pRenderTarget) {
        hr = g_pRenderTarget->CreateBitmapFromWicBitmap(pConverter, nullptr, &pNewBitmap);
    }

    if (SUCCEEDED(hr) && pNewBitmap) {
        ClearAnimationFrames(hWnd);
        SafeRelease(&g_pBitmap);
        g_pBitmap = pNewBitmap;

        D2D1_SIZE_F size = g_pBitmap->GetSize();

        g_zoom = 1.0f;
        g_panX = 0.0f;
        g_panY = 0.0f;
        g_isPanning = false;
        g_overlayOpacity = 0.0f;

        if (!g_isFullscreen) {
            SIZE clientSize = ComputeDefaultClientSize(size);
            ResizeWindowToClientSize(hWnd, clientSize);
        }

        if (g_pRenderTarget) {
            RECT clientRect; GetClientRect(hWnd, &clientRect);
            g_pRenderTarget->Resize(D2D1::SizeU(clientRect.right - clientRect.left, clientRect.bottom - clientRect.top));
        }

        std::wstring resSuffix = L" - " + std::to_wstring((int)size.width) + L"x" + std::to_wstring((int)size.height);

        if (!customTitle.empty()) {
            SetWindowTextW(hWnd, customTitle.c_str());
        } else {
            wchar_t fullPath[MAX_PATH];
            GetFullPathNameW(path.c_str(), MAX_PATH, fullPath, nullptr);
            std::wstring title = std::wstring(fullPath) + resSuffix;
            SetWindowTextW(hWnd, title.c_str());
        }

        InvalidateRect(hWnd, nullptr, FALSE);
    } else {
        SafeRelease(&pNewBitmap);
        std::wstring msg = BuildLoadFailureMessage(path);
        MessageBoxW(hWnd, msg.c_str(), L"Image Load Failed", MB_OK | MB_ICONERROR);
    }

    SafeRelease(&pDecoder);
    SafeRelease(&pSource);
    SafeRelease(&pConverter);
}

LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_GETMINMAXINFO: {
            MINMAXINFO* mmi = (MINMAXINFO*)lParam;
            RECT rect = { 0, 0, g_minClientSize, g_minClientSize };
            DWORD dwStyle = (DWORD)GetWindowLongPtrW(hWnd, GWL_STYLE);
            AdjustWindowRect(&rect, dwStyle, FALSE);
            mmi->ptMinTrackSize.x = rect.right - rect.left;
            mmi->ptMinTrackSize.y = rect.bottom - rect.top;
            return 0;
        }

        case WM_DPICHANGED: {
            RECT* prcNewWindow = (RECT*)lParam;
            SetWindowPos(hWnd, nullptr,
                prcNewWindow->left, prcNewWindow->top,
                prcNewWindow->right - prcNewWindow->left,
                prcNewWindow->bottom - prcNewWindow->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }

        case WM_SIZE: {
            if (wParam == SIZE_MINIMIZED) {
                return 0;
            }
            UINT width = LOWORD(lParam);
            UINT height = HIWORD(lParam);
            if (g_pRenderTarget && width > 0 && height > 0) {
                g_pRenderTarget->Resize(D2D1::SizeU(width, height));
            }
            InvalidateRect(hWnd, nullptr, FALSE);
            return 0;
        }

        case WM_TIMER: {
            if (wParam == 1) {
                DWORD elapsed = GetTickCount() - g_overlayShowTime;

                if (elapsed > 2000) {
                    g_overlayOpacity = 0.0f;
                    KillTimer(hWnd, 1);
                } else if (elapsed > 1000) {
                    g_overlayOpacity = 1.0f - ((elapsed - 1000) / 1000.0f);
                } else {
                    g_overlayOpacity = 1.0f;
                }
                InvalidateRect(hWnd, nullptr, FALSE);
            } else if (wParam == 2) {
                if (g_isAnimated && !g_animFrames.empty()) {
                    g_animFrameIndex = (g_animFrameIndex + 1) % g_animFrames.size();
                    int nextDelay = g_animDelaysMs[g_animFrameIndex];
                    SetTimer(hWnd, 2, (UINT)nextDelay, nullptr);
                    InvalidateRect(hWnd, nullptr, FALSE);
                }
            }
            return 0;
        }

        case WM_KEYDOWN: {
            if (wParam == '1') {
                g_zoom = 1.0f;
                g_panX = 0.0f;
                g_panY = 0.0f;
                ShowOverlayText(hWnd, L"Zoom: 100%");
                InvalidateRect(hWnd, nullptr, FALSE);
            }
            else if (wParam == '2') {
                g_zoom = 1.0f;
                g_panX = 0.0f;
                g_panY = 0.0f;
                ID2D1Bitmap* pDisplayBitmap = GetCurrentDisplayBitmap();
                if (pDisplayBitmap && !g_isFullscreen) {
                    SIZE clientSize = ComputeDefaultClientSize(pDisplayBitmap->GetSize());
                    ResizeWindowToClientSize(hWnd, clientSize);
                }
                ShowOverlayText(hWnd, L"Reset to Default");
                InvalidateRect(hWnd, nullptr, FALSE);
            }
            else if (wParam == 'P') {
                g_pixelated = !g_pixelated;
                ShowOverlayText(hWnd, g_pixelated ? L"Filter: Pixelated" : L"Filter: Smooth");
                InvalidateRect(hWnd, nullptr, FALSE);
            }
            else if (wParam == VK_F11) {
                ToggleFullscreen(hWnd);
            }
            else if (wParam == 'O' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                OpenImageDialog(hWnd);
            }
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hWnd, &ps);

            if (g_pRenderTarget) {
                g_pRenderTarget->BeginDraw();
                g_pRenderTarget->Clear(D2D1::ColorF(D2D1::ColorF::Black));
                D2D1_SIZE_F rtSize = g_pRenderTarget->GetSize();
                ID2D1Bitmap* pDisplayBitmap = GetCurrentDisplayBitmap();

                if (pDisplayBitmap && rtSize.width > 0 && rtSize.height > 0) {
                    D2D1_SIZE_F imgSize = pDisplayBitmap->GetSize();

                    if (imgSize.width > 0 && imgSize.height > 0) {
                        float scaleX = rtSize.width / imgSize.width;
                        float scaleY = rtSize.height / imgSize.height;
                        float baseScale = (scaleX < scaleY) ? scaleX : scaleY;

                        float cx = (rtSize.width - (imgSize.width * baseScale)) / 2.0f;
                        float cy = (rtSize.height - (imgSize.height * baseScale)) / 2.0f;

                        D2D1::Matrix3x2F transform =
                            D2D1::Matrix3x2F::Scale(baseScale * g_zoom, baseScale * g_zoom) *
                            D2D1::Matrix3x2F::Translation(cx + g_panX, cy + g_panY);

                        g_pRenderTarget->SetTransform(transform);

                        D2D1_BITMAP_INTERPOLATION_MODE interp = g_pixelated
                            ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR
                            : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;

                        g_pRenderTarget->DrawBitmap(
                            pDisplayBitmap,
                            D2D1::RectF(0.0f, 0.0f, imgSize.width, imgSize.height),
                            1.0f,
                            interp);

                        g_pRenderTarget->SetTransform(D2D1::Matrix3x2F::Identity());
                    }
                }

                if (g_overlayOpacity > 0.0f && g_pTextFormat && g_pWhiteBrush && g_pBlackBrush) {
                    D2D1_RECT_F textRect = D2D1::RectF(0.0f, 20.0f, rtSize.width, rtSize.height);

                    g_pWhiteBrush->SetOpacity(g_overlayOpacity);
                    g_pBlackBrush->SetOpacity(g_overlayOpacity);

                    for (int dx = -2; dx <= 2; dx += 2) {
                        for (int dy = -2; dy <= 2; dy += 2) {
                            if (dx == 0 && dy == 0) continue;
                            D2D1_RECT_F offset = D2D1::RectF(textRect.left + dx, textRect.top + dy, textRect.right + dx, textRect.bottom + dy);
                            g_pRenderTarget->DrawTextW(g_overlayText.c_str(), (UINT32)g_overlayText.length(), g_pTextFormat, offset, g_pBlackBrush);
                        }
                    }
                    g_pRenderTarget->DrawTextW(g_overlayText.c_str(), (UINT32)g_overlayText.length(), g_pTextFormat, textRect, g_pWhiteBrush);
                }

                HRESULT hr = g_pRenderTarget->EndDraw();
                if (hr == D2DERR_RECREATE_TARGET) {
                    SafeRelease(&g_pRenderTarget);
                    SafeRelease(&g_pWhiteBrush);
                    SafeRelease(&g_pBlackBrush);
                    SafeRelease(&g_pBitmap);
                }
            }

            EndPaint(hWnd, &ps);
            return 0;
        }

        case WM_MOUSEWHEEL: {
            ID2D1Bitmap* pDisplayBitmap = GetCurrentDisplayBitmap();
            if (!pDisplayBitmap || !g_pRenderTarget) return 0;

            float delta = GET_WHEEL_DELTA_WPARAM(wParam);
            float zoomMultiplier = (delta > 0) ? 1.15f : (1.0f / 1.15f);
            float newZoom = g_zoom * zoomMultiplier;

            if (newZoom < 0.01f) newZoom = 0.01f;
            if (newZoom > 50.0f) newZoom = 50.0f;

            POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ScreenToClient(hWnd, &pt);

            D2D1_SIZE_F rtSize = g_pRenderTarget->GetSize();
            D2D1_SIZE_F imgSize = pDisplayBitmap->GetSize();
            if (rtSize.width <= 0 || rtSize.height <= 0 || imgSize.width <= 0 || imgSize.height <= 0) return 0;

            float scaleX = rtSize.width / imgSize.width;
            float scaleY = rtSize.height / imgSize.height;
            float baseScale = (scaleX < scaleY) ? scaleX : scaleY;

            float cx = (rtSize.width - (imgSize.width * baseScale)) / 2.0f;
            float cy = (rtSize.height - (imgSize.height * baseScale)) / 2.0f;

            float currentOffsetX = cx + g_panX;
            float currentOffsetY = cy + g_panY;

            float newOffsetX = pt.x - (pt.x - currentOffsetX) * (newZoom / g_zoom);
            float newOffsetY = pt.y - (pt.y - currentOffsetY) * (newZoom / g_zoom);

            g_panX = newOffsetX - cx;
            g_panY = newOffsetY - cy;
            g_zoom = newZoom;

            std::wstring zoomStr = L"Zoom: " + std::to_wstring((int)(g_zoom * 100)) + L"%";
            ShowOverlayText(hWnd, zoomStr);
            return 0;
        }

        case WM_LBUTTONDOWN: {
            g_isPanning = true;
            g_lastMousePos.x = GET_X_LPARAM(lParam);
            g_lastMousePos.y = GET_Y_LPARAM(lParam);
            SetCapture(hWnd);
            SetCursor(LoadCursor(nullptr, IDC_SIZEALL));
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (g_isPanning) {
                int x = GET_X_LPARAM(lParam);
                int y = GET_Y_LPARAM(lParam);
                g_panX += (x - g_lastMousePos.x);
                g_panY += (y - g_lastMousePos.y);
                g_lastMousePos.x = x;
                g_lastMousePos.y = y;
                InvalidateRect(hWnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (g_isPanning) {
                g_isPanning = false;
                ReleaseCapture();
                SetCursor(LoadCursor(nullptr, IDC_HAND));
            }
            return 0;
        }

        case WM_CAPTURECHANGED: {
            g_isPanning = false;
            return 0;
        }

        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursor(nullptr, g_isPanning ? IDC_SIZEALL : IDC_HAND));
                return TRUE;
            }
            break;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_DROPFILES: {
            HDROP hDrop = (HDROP)wParam;
            wchar_t path[MAX_PATH];
            if (DragQueryFileW(hDrop, 0, path, MAX_PATH)) {
                LoadImageFromPath(hWnd, path);
            }
            DragFinish(hDrop);
            return 0;
        }

        case WM_DESTROY: {
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
    EnableDpiAwareness();++
    g_hInstance = hInst;

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_pD2DFactory);
    if (FAILED(hr) || !g_pD2DFactory) {
        MessageBoxW(nullptr, L"Failed to initialize Direct2D. The application cannot continue.",
            L"Startup Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_pWICFactory));
    if (FAILED(hr) || !g_pWICFactory) {
        MessageBoxW(nullptr, L"Failed to initialize the Windows Imaging Component (WIC). The application cannot continue.",
            L"Startup Error", MB_OK | MB_ICONERROR);
        SafeRelease(&g_pD2DFactory);
        return 1;
    }

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&g_pDWriteFactory));
    if (FAILED(hr) || !g_pDWriteFactory) {
        MessageBoxW(nullptr, L"Failed to initialize DirectWrite. The zoom/status overlay will be disabled.",
            L"Startup Warning", MB_OK | MB_ICONWARNING);
    } else {
        hr = g_pDWriteFactory->CreateTextFormat(
            L"Arial", nullptr,
            DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            32.0f, L"en-us", &g_pTextFormat
        );
        if (SUCCEEDED(hr) && g_pTextFormat) {
            g_pTextFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            MessageBoxW(nullptr, L"Failed to create the overlay text format. The zoom/status overlay will be disabled.",
                L"Startup Warning", MB_OK | MB_ICONWARNING);
        }
    }

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = g_wndClassName;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    DWORD dwStyle = WS_OVERLAPPEDWINDOW;
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"Images", dwStyle,
        CW_USEDEFAULT, CW_USEDEFAULT, 500, 500, nullptr, nullptr, hInst, nullptr);

    DragAcceptFiles(hwnd, TRUE);

    int argc;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv != nullptr) {
        if (argc > 1) {
            LoadImageFromPath(hwnd, argv[1]);
        } else {
            wchar_t exePath[MAX_PATH];
            GetModuleFileNameW(nullptr, exePath, MAX_PATH);

            std::wstring defaultImgPath = exePath;
            size_t lastSlash = defaultImgPath.find_last_of(L"\\/");
            if (lastSlash != std::wstring::npos) {
                defaultImgPath = defaultImgPath.substr(0, lastSlash + 1) + L"noimg.png";
            }

            LoadImageFromPath(hwnd, defaultImgPath, L"No image");
        }
        LocalFree(argv);
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    ClearAnimationFrames(nullptr);
    SafeRelease(&g_pTextFormat);
    SafeRelease(&g_pDWriteFactory);
    SafeRelease(&g_pWhiteBrush);
    SafeRelease(&g_pBlackBrush);
    SafeRelease(&g_pBitmap);
    SafeRelease(&g_pRenderTarget);
    SafeRelease(&g_pWICFactory);
    SafeRelease(&g_pD2DFactory);
    UnregisterClassW(g_wndClassName, hInst);
    CoUninitialize();

    return 0;
}