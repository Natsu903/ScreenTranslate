#include "UiaTextSource.hpp"
#include "PathUtils.hpp"
#include "domain/logger.hpp"

#include <objbase.h>
#include <ole2.h>
#include <oleauto.h>
#include <UIAutomation.h>
#include <psapi.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <algorithm>
#include <cctype>
#include <cwctype>

#pragma comment(lib, "oleaut32.lib")

namespace st::platform::windows {

namespace {

std::wstring ToLowerW(std::wstring_view s) {
    std::wstring out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

bool IsDesktopLocked() {
    HDESK desk = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desk) {
        return true;
    }
    ::CloseDesktop(desk);
    return false;
}

std::wstring GetProcessLeafName(DWORD pid) {
    if (pid == 0) {
        return {};
    }
    wil::unique_handle proc(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!proc) {
        return {};
    }
    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = static_cast<DWORD>(std::size(buf));
    if (!::QueryFullProcessImageNameW(proc.get(), 0, buf, &len) || len == 0) {
        return {};
    }
    return std::filesystem::path(std::wstring_view(buf, len)).filename().wstring();
}

bool IsBuiltInShellExcluded(std::wstring_view leaf) {
    static constexpr std::wstring_view kShellApps[] = {
        L"lockapp.exe",
        L"shellexperiencehost.exe",
        L"startmenuexperiencehost.exe",
        L"searchhost.exe",
        L"searchapp.exe",
        L"taskmgr.exe",
        L"dwm.exe",
        L"textinputhost.exe",
        L"snippingtool.exe",
        L"screenclippinghost.exe",
    };
    for (auto app : kShellApps) {
        if (leaf == app) {
            return true;
        }
    }
    return false;
}

bool IsExcludedApp(HWND hwnd, const std::vector<std::string>& excludedApps,
                   DWORD& outPid, std::string& outLeafUtf8) {
    outPid = 0;
    outLeafUtf8.clear();
    if (!hwnd) {
        return true;
    }
    ::GetWindowThreadProcessId(hwnd, &outPid);
    if (outPid == 0 || outPid == ::GetCurrentProcessId()) {
        return true;
    }
    const std::wstring leaf = ToLowerW(GetProcessLeafName(outPid));
    outLeafUtf8 = WideToUtf8(leaf);
    if (IsBuiltInShellExcluded(leaf)) {
        return true;
    }
    for (const auto& ex : excludedApps) {
        if (!ex.empty() && ToLowerW(Utf8ToWide(ex)) == leaf) {
            return true;
        }
    }
    return false;
}

bool IsNonTextInteractiveControl(IUIAutomationElement* elem) {
    if (!elem) {
        return false;
    }
    CONTROLTYPEID ct = 0;
    if (FAILED(elem->get_CurrentControlType(&ct))) {
        return false;
    }
    switch (ct) {
        case UIA_ScrollBarControlTypeId:
        case UIA_ThumbControlTypeId:
        case UIA_ButtonControlTypeId:
        case UIA_SliderControlTypeId:
        case UIA_TabItemControlTypeId:
        case UIA_MenuItemControlTypeId:
        case UIA_MenuControlTypeId:
        case UIA_MenuBarControlTypeId:
        case UIA_ToolBarControlTypeId:
        case UIA_TitleBarControlTypeId:
        case UIA_SplitButtonControlTypeId:
        case UIA_HeaderControlTypeId:
        case UIA_HeaderItemControlTypeId:
        case UIA_CheckBoxControlTypeId:
        case UIA_RadioButtonControlTypeId:
        case UIA_ComboBoxControlTypeId:
        case UIA_ProgressBarControlTypeId:
        case UIA_TreeItemControlTypeId:
        case UIA_ListItemControlTypeId:
            return true;
        default:
            return false;
    }
}

bool IsExplorerEditableElement(IUIAutomationElement* elem) {
    if (!elem) {
        return false;
    }
    CONTROLTYPEID ct = 0;
    if (FAILED(elem->get_CurrentControlType(&ct))) {
        return false;
    }
    return ct == UIA_EditControlTypeId || ct == UIA_DocumentControlTypeId;
}

bool TryExtractWin32EditSelection(POINT pt, DWORD targetPid, std::wstring& outText,
                                  RECT& outAnchorRect, bool& outTruncatedAtLimit) {
    outTruncatedAtLimit = false;
    HWND child = ::WindowFromPoint(pt);
    if (!child) {
        return false;
    }
    DWORD pid = 0;
    ::GetWindowThreadProcessId(child, &pid);
    if (targetPid != 0 && pid != targetPid) {
        return false;
    }
    const LONG_PTR style = ::GetWindowLongPtrW(child, GWL_STYLE);
    if ((style & ES_PASSWORD) != 0) {
        return false;
    }
    wchar_t cls[128]{};
    if (::GetClassNameW(child, cls, static_cast<int>(std::size(cls))) <= 0) {
        return false;
    }
    const std::wstring lowerCls = ToLowerW(cls);
    if (lowerCls.find(L"edit") == std::wstring::npos) {
        return false;
    }
    DWORD startPos = 0;
    DWORD endPos = 0;
    DWORD_PTR selRes = 0;
    if (!::SendMessageTimeoutW(child, EM_GETSEL, reinterpret_cast<WPARAM>(&startPos),
                               reinterpret_cast<LPARAM>(&endPos),
                               SMTO_ABORTIFHUNG | SMTO_BLOCK, 40, &selRes)) {
        return false;
    }
    if (endPos <= startPos) {
        return false;
    }
    if ((endPos - startPos) > UiaTextSource::kMaxCardTextChars) {
        endPos = startPos + static_cast<DWORD>(UiaTextSource::kMaxCardTextChars);
        outTruncatedAtLimit = true;
    }
    DWORD_PTR lenRes = 0;
    if (!::SendMessageTimeoutW(child, WM_GETTEXTLENGTH, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 40,
                               &lenRes)) {
        return false;
    }
    const std::size_t totalLen = static_cast<std::size_t>(lenRes);
    if (totalLen == 0 || startPos >= totalLen || totalLen > 262144) {
        return false;
    }
    std::wstring buf(totalLen + 1, L'\0');
    DWORD_PTR gotRes = 0;
    if (!::SendMessageTimeoutW(child, WM_GETTEXT, static_cast<WPARAM>(buf.size()),
                               reinterpret_cast<LPARAM>(buf.data()),
                               SMTO_ABORTIFHUNG | SMTO_BLOCK, 40, &gotRes)) {
        return false;
    }
    const std::size_t copied = std::min<std::size_t>(static_cast<std::size_t>(gotRes), totalLen);
    const std::size_t clampedEnd = std::min<std::size_t>(endPos, copied);
    if (clampedEnd <= startPos) {
        return false;
    }
    std::wstring selected = buf.substr(startPos, clampedEnd - startPos);
    if (selected.empty()) {
        return false;
    }
    outText = std::move(selected);
    RECT rc{};
    if (::GetWindowRect(child, &rc)) {
        outAnchorRect = rc;
    }
    return true;
}

std::wstring TrimOuterWhitespace(std::wstring_view s) {
    std::size_t start = 0;
    while (start < s.size() && (std::iswspace(s[start]) || s[start] < 32)) {
        if (s[start] == L'\n' || s[start] == L'\r') {
            ++start;
            continue;
        }
        ++start;
    }
    std::size_t end = s.size();
    while (end > start && (std::iswspace(s[end - 1]) || s[end - 1] < 32)) {
        --end;
    }
    return std::wstring(s.substr(start, end - start));
}

bool RectsFromSafeArray(SAFEARRAY* psa, std::vector<RECT>& outRects) {
    if (!psa) {
        return false;
    }
    LONG lBound = 0;
    LONG uBound = -1;
    if (FAILED(::SafeArrayGetLBound(psa, 1, &lBound)) ||
        FAILED(::SafeArrayGetUBound(psa, 1, &uBound))) {
        return false;
    }
    const LONG count = uBound - lBound + 1;
    if (count < 4 || (count % 4) != 0) {
        return false;
    }
    double* data = nullptr;
    if (FAILED(::SafeArrayAccessData(psa, reinterpret_cast<void**>(&data))) || !data) {
        return false;
    }
    for (LONG i = 0; i < count; i += 4) {
        RECT r{};
        r.left = static_cast<LONG>(data[i]);
        r.top = static_cast<LONG>(data[i + 1]);
        r.right = static_cast<LONG>(data[i] + data[i + 2]);
        r.bottom = static_cast<LONG>(data[i + 1] + data[i + 3]);
        if (r.right > r.left && r.bottom > r.top) {
            outRects.push_back(r);
        }
    }
    ::SafeArrayUnaccessData(psa);
    return !outRects.empty();
}

RECT UnionRects(const std::vector<RECT>& rects) {
    if (rects.empty()) {
        return RECT{};
    }
    RECT u = rects.front();
    for (std::size_t i = 1; i < rects.size(); ++i) {
        u.left = std::min(u.left, rects[i].left);
        u.top = std::min(u.top, rects[i].top);
        u.right = std::max(u.right, rects[i].right);
        u.bottom = std::max(u.bottom, rects[i].bottom);
    }
    return u;
}

bool PointInAnyRect(POINT pt, const std::vector<RECT>& rects, int tolPx = 3) {
    for (const auto& r : rects) {
        if (pt.x >= r.left - tolPx && pt.x <= r.right + tolPx &&
            pt.y >= r.top - tolPx && pt.y <= r.bottom + tolPx) {
            return true;
        }
    }
    return false;
}

bool ExtractSelectionFromTextPattern(IUIAutomationTextPattern* tp,
                                     std::wstring& outText,
                                     RECT& outAnchorRect,
                                     bool& outHasBoundingRects,
                                     bool& outTruncatedAtLimit) {
    outHasBoundingRects = false;
    outTruncatedAtLimit = false;
    if (!tp) {
        return false;
    }
    wil::com_ptr<IUIAutomationTextRangeArray> ranges;
    if (FAILED(tp->GetSelection(&ranges)) || !ranges) {
        return false;
    }
    int length = 0;
    ranges->get_Length(&length);
    std::wstring collected;
    std::vector<RECT> allRects;
    const int probeMax = static_cast<int>(UiaTextSource::kMaxCardTextChars + 1);
    for (int i = 0; i < length; ++i) {
        wil::com_ptr<IUIAutomationTextRange> range;
        if (SUCCEEDED(ranges->GetElement(i, &range)) && range) {
            wil::unique_bstr bstr;
            if (SUCCEEDED(range->GetText(probeMax, &bstr)) && bstr) {
                std::wstring part(bstr.get(), ::SysStringLen(bstr.get()));
                if (!part.empty()) {
                    if (part.size() > UiaTextSource::kMaxCardTextChars) {
                        outTruncatedAtLimit = true;
                        part.resize(UiaTextSource::kMaxCardTextChars);
                    }
                    if (!collected.empty()) {
                        collected.push_back(L'\n');
                    }
                    collected.append(part);
                    if (collected.size() > UiaTextSource::kMaxCardTextChars) {
                        outTruncatedAtLimit = true;
                        collected.resize(UiaTextSource::kMaxCardTextChars);
                    }
                    SAFEARRAY* rectArr = nullptr;
                    if (SUCCEEDED(range->GetBoundingRectangles(&rectArr)) && rectArr) {
                        RectsFromSafeArray(rectArr, allRects);
                        ::SafeArrayDestroy(rectArr);
                    }
                }
            }
        }
        if (outTruncatedAtLimit) {
            break;
        }
    }
    const std::wstring trimmed = TrimOuterWhitespace(collected);
    if (trimmed.empty()) {
        return false;
    }
    outText = std::move(collected);
    if (!allRects.empty()) {
        outAnchorRect = UnionRects(allRects);
        outHasBoundingRects = true;
    }
    return true;
}

bool TryExtractDragSelectionFromChain(
    IUIAutomation* uia,
    IUIAutomationElement* startElem,
    DWORD targetPid,
    std::chrono::steady_clock::time_point startTime,
    int maxDepth,
    bool& outIsPassword,
    bool& outSupported,
    std::wstring& outText,
    RECT& outAnchorRect,
    bool& outHasBoundingRects,
    bool& outTruncatedAtLimit) {
    outIsPassword = false;
    outHasBoundingRects = false;
    outTruncatedAtLimit = false;
    if (!uia || !startElem) {
        return false;
    }

    wil::com_ptr<IUIAutomationTreeWalker> walker;
    uia->get_ControlViewWalker(&walker);

    wil::com_ptr<IUIAutomationElement> cur(startElem);
    for (int depth = 0; depth < maxDepth && cur; ++depth) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - startTime)
                                 .count();
        if (elapsed > UiaTextSource::kTimeoutMs) {
            break;
        }

        int elemPid = 0;
        if (targetPid != 0 && SUCCEEDED(cur->get_CurrentProcessId(&elemPid)) && elemPid != 0 &&
            static_cast<DWORD>(elemPid) != targetPid) {
            break;
        }

        BOOL isPwd = FALSE;
        if (SUCCEEDED(cur->get_CurrentIsPassword(&isPwd)) && isPwd) {
            outIsPassword = true;
            return false;
        }

        wil::com_ptr<IUIAutomationTextPattern> tp;
        if (SUCCEEDED(cur->GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&tp))) && tp) {
            outSupported = true;
            if (ExtractSelectionFromTextPattern(tp.get(), outText, outAnchorRect,
                                                outHasBoundingRects, outTruncatedAtLimit)) {
                return true;
            }
        }

        wil::com_ptr<IUIAutomationTextPattern> tp2;
        if (SUCCEEDED(cur->GetCurrentPatternAs(UIA_TextPattern2Id, IID_PPV_ARGS(&tp2))) && tp2) {
            outSupported = true;
            if (ExtractSelectionFromTextPattern(tp2.get(), outText, outAnchorRect,
                                                outHasBoundingRects, outTruncatedAtLimit)) {
                return true;
            }
        }

        wil::com_ptr<IUIAutomationTextChildPattern> childPat;
        if (SUCCEEDED(cur->GetCurrentPatternAs(UIA_TextChildPatternId, IID_PPV_ARGS(&childPat))) &&
            childPat) {
            wil::com_ptr<IUIAutomationElement> container;
            if (SUCCEEDED(childPat->get_TextContainer(&container)) && container) {
                BOOL containerPwd = FALSE;
                if (SUCCEEDED(container->get_CurrentIsPassword(&containerPwd)) && containerPwd) {
                    outIsPassword = true;
                    return false;
                }
                wil::com_ptr<IUIAutomationTextPattern> containerTp;
                if (SUCCEEDED(container->GetCurrentPatternAs(UIA_TextPatternId,
                                                             IID_PPV_ARGS(&containerTp))) &&
                    containerTp) {
                    outSupported = true;
                    if (ExtractSelectionFromTextPattern(containerTp.get(), outText, outAnchorRect,
                                                        outHasBoundingRects, outTruncatedAtLimit)) {
                        return true;
                    }
                }
            }
        }

        if (!walker) {
            break;
        }
        wil::com_ptr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(cur.get(), &parent))) {
            break;
        }
        cur = std::move(parent);
    }
    return false;
}

wil::com_ptr<IUIAutomationTextPattern> FindHoverTextPattern(
    IUIAutomation* uia,
    IUIAutomationElement* startElem,
    DWORD targetPid,
    std::chrono::steady_clock::time_point startTime,
    int maxDepth,
    bool& outIsPassword) {
    outIsPassword = false;
    if (!uia || !startElem) {
        return nullptr;
    }

    wil::com_ptr<IUIAutomationTreeWalker> walker;
    uia->get_ControlViewWalker(&walker);

    wil::com_ptr<IUIAutomationElement> cur(startElem);
    for (int depth = 0; depth < maxDepth && cur; ++depth) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - startTime)
                                 .count();
        if (elapsed > UiaTextSource::kTimeoutMs) {
            break;
        }

        int elemPid = 0;
        if (targetPid != 0 && SUCCEEDED(cur->get_CurrentProcessId(&elemPid)) && elemPid != 0 &&
            static_cast<DWORD>(elemPid) != targetPid) {
            break;
        }

        BOOL isPwd = FALSE;
        if (SUCCEEDED(cur->get_CurrentIsPassword(&isPwd)) && isPwd) {
            outIsPassword = true;
            return nullptr;
        }

        wil::com_ptr<IUIAutomationTextPattern> tp;
        if (SUCCEEDED(cur->GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&tp))) && tp) {
            return tp;
        }

        wil::com_ptr<IUIAutomationTextChildPattern> childPat;
        if (SUCCEEDED(cur->GetCurrentPatternAs(UIA_TextChildPatternId, IID_PPV_ARGS(&childPat))) &&
            childPat) {
            wil::com_ptr<IUIAutomationElement> container;
            if (SUCCEEDED(childPat->get_TextContainer(&container)) && container) {
                BOOL containerPwd = FALSE;
                if (SUCCEEDED(container->get_CurrentIsPassword(&containerPwd)) && containerPwd) {
                    outIsPassword = true;
                    return nullptr;
                }
                wil::com_ptr<IUIAutomationTextPattern> containerTp;
                if (SUCCEEDED(container->GetCurrentPatternAs(UIA_TextPatternId,
                                                             IID_PPV_ARGS(&containerTp))) &&
                    containerTp) {
                    return containerTp;
                }
            }
        }

        if (!walker) {
            break;
        }
        wil::com_ptr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(cur.get(), &parent))) {
            break;
        }
        cur = std::move(parent);
    }
    return nullptr;
}

}  // namespace

UiaTextSource::~UiaTextSource() {
    Stop();
}

void UiaTextSource::Start(ResultCallback onExtracted, UnsupportedCallback onUnsupported) {
    if (running_.load()) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        onExtracted_ = std::move(onExtracted);
        onUnsupported_ = std::move(onUnsupported);
    }
    running_.store(true);
    worker_ = std::jthread([this](std::stop_token st) { WorkerMain(st); });
}

void UiaTextSource::Stop() {
    if (!running_.exchange(false)) {
        return;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
}

void UiaTextSource::UpdateConfig(const UiaTextSourceConfig& config) {
    std::lock_guard lock(mutex_);
    config_ = config;
}

void UiaTextSource::SubmitGesture(const SelectionGestureEvent& ev) {
    if (!running_.load()) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        // Keep queue bounded; for hover keep only latest
        if (ev.kind == SelectionGestureKind::Hover) {
            std::erase_if(queue_, [](const PendingJob& j) {
                return j.ev.kind == SelectionGestureKind::Hover;
            });
        }
        if (queue_.size() >= 4) {
            queue_.pop_front();
        }
        queue_.push_back(PendingJob{ev});
    }
    cv_.notify_one();
}

void UiaTextSource::InvalidateGeneration(std::uint64_t minValidGeneration) {
    minValidGeneration_.store(minValidGeneration);
}

void UiaTextSource::NotifyCursorMoved(POINT pt) {
    std::lock_guard lock(mutex_);
    if (!waitingHoverLeaveWord_) {
        return;
    }
    const RECT& r = lastHoverWordRect_;
    if (pt.x < r.left - 4 || pt.x > r.right + 4 || pt.y < r.top - 4 || pt.y > r.bottom + 4) {
        waitingHoverLeaveWord_ = false;
    }
}

void UiaTextSource::ClearDedupe() {
    std::lock_guard lock(mutex_);
    lastDedupeHwnd_ = nullptr;
    lastDedupeText_.clear();
    lastDedupeLang_.clear();
    lastDedupeModelGen_ = 0;
    lastDedupeTime_ = {};
    waitingHoverLeaveWord_ = false;
}

void UiaTextSource::WorkerMain(std::stop_token stopToken) {
    const HRESULT comHr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(comHr)) {
        running_.store(false);
        return;
    }

    wil::com_ptr<IUIAutomation> uia;
    HRESULT uiaHr = ::CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&uia));
    if (FAILED(uiaHr) || !uia) {
        uiaHr = ::CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&uia));
    }
    if (SUCCEEDED(uiaHr) && uia) {
        wil::com_ptr<IUIAutomation2> uia2;
        if (SUCCEEDED(uia->QueryInterface(IID_PPV_ARGS(&uia2))) && uia2) {
            uia2->put_ConnectionTimeout(kTimeoutMs);
            uia2->put_TransactionTimeout(kTimeoutMs);
        }
    }

    while (!stopToken.stop_requested() && running_.load()) {
        PendingJob job;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&]() {
                return stopToken.stop_requested() || !running_.load() || !queue_.empty();
            });
            if (stopToken.stop_requested() || !running_.load()) {
                break;
            }
            job = queue_.front();
            queue_.pop_front();
        }

        if (!uia || job.ev.generation < minValidGeneration_.load() || IsDesktopLocked()) {
            continue;
        }

        const auto startTime = std::chrono::steady_clock::now();
        UiaTextSourceConfig cfg;
        ResultCallback onExtracted;
        UnsupportedCallback onUnsupported;
        {
            std::lock_guard lock(mutex_);
            cfg = config_;
            onExtracted = onExtracted_;
            onUnsupported = onUnsupported_;
        }

        HWND upHwnd = job.ev.targetRootHwnd ? job.ev.targetRootHwnd : ::WindowFromPoint(job.ev.upPoint);
        if (HWND upRoot = upHwnd ? ::GetAncestor(upHwnd, GA_ROOT) : nullptr) {
            upHwnd = upRoot;
        }
        HWND downHwnd = ::WindowFromPoint(job.ev.downPoint);
        if (HWND downRoot = downHwnd ? ::GetAncestor(downHwnd, GA_ROOT) : nullptr) {
            downHwnd = downRoot;
        }

        HWND targetHwnd = upHwnd;
        POINT hitPoint = job.ev.upPoint;
        if (job.ev.kind == SelectionGestureKind::Drag) {
            DWORD upPid = 0;
            if (upHwnd) {
                ::GetWindowThreadProcessId(upHwnd, &upPid);
            }
            if (upPid == ::GetCurrentProcessId() && downHwnd) {
                // Drag started in another app and released over our floating card:
                // anchor UIA extraction on downHwnd/downPoint instead of dropping.
                targetHwnd = downHwnd;
                hitPoint = job.ev.downPoint;
            } else if (downHwnd && upHwnd && downHwnd != upHwnd) {
                continue;
            }
        }
        if (!targetHwnd) {
            targetHwnd = ::GetForegroundWindow();
        }
        DWORD targetPid = 0;
        std::string targetAppLeaf;
        if (IsExcludedApp(targetHwnd, cfg.excludedApplications, targetPid, targetAppLeaf)) {
            continue;
        }

        std::wstring extractedWide;
        RECT anchorRect{hitPoint.x, hitPoint.y, hitPoint.x + 1, hitPoint.y + 1};
        bool supported = false;
        bool hasBoundingRects = false;
        bool nonTextUiControl = false;
        bool truncatedAtLimit = false;

        if (job.ev.kind == SelectionGestureKind::Drag) {
            wil::com_ptr<IUIAutomationElement> elem;
            uia->ElementFromPoint(hitPoint, &elem);
            if (targetAppLeaf == "explorer.exe") {
                wil::com_ptr<IUIAutomationElement> focusedCheck;
                uia->GetFocusedElement(&focusedCheck);
                if (!IsExplorerEditableElement(elem.get()) &&
                    !IsExplorerEditableElement(focusedCheck.get())) {
                    continue;
                }
            }
            if (IsNonTextInteractiveControl(elem.get()) && !job.ev.wasIBeamCursor) {
                continue;
            }
            nonTextUiControl = IsNonTextInteractiveControl(elem.get());

            bool isPassword = false;
            bool extractedOk = TryExtractDragSelectionFromChain(
                uia.get(), elem.get(), targetPid, startTime, 32, isPassword, supported,
                extractedWide, anchorRect, hasBoundingRects, truncatedAtLimit);
            if (!extractedOk && !isPassword) {
                wil::com_ptr<IUIAutomationElement> focused;
                if (SUCCEEDED(uia->GetFocusedElement(&focused)) && focused) {
                    extractedOk = TryExtractDragSelectionFromChain(
                        uia.get(), focused.get(), targetPid, startTime, 32, isPassword, supported,
                        extractedWide, anchorRect, hasBoundingRects, truncatedAtLimit);
                }
            }
            if (!extractedOk && !isPassword && elem) {
                const auto elapsedNow = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - startTime)
                                            .count();
                if (elapsedNow < kTimeoutMs - 80) {
                    VARIANT vtTrue;
                    vtTrue.vt = VT_BOOL;
                    vtTrue.boolVal = VARIANT_TRUE;
                    wil::com_ptr<IUIAutomationCondition> cond;
                    if (SUCCEEDED(uia->CreatePropertyCondition(
                            UIA_IsTextPatternAvailablePropertyId, vtTrue, &cond)) &&
                        cond) {
                        wil::com_ptr<IUIAutomationElementArray> found;
                        if (SUCCEEDED(elem->FindAll(TreeScope_Subtree, cond.get(), &found)) &&
                            found) {
                            int fLen = 0;
                            found->get_Length(&fLen);
                            for (int fi = 0; fi < std::min(fLen, 6); ++fi) {
                                wil::com_ptr<IUIAutomationElement> sub;
                                if (SUCCEEDED(found->GetElement(fi, &sub)) && sub) {
                                    wil::com_ptr<IUIAutomationTextPattern> subTp;
                                    if (SUCCEEDED(sub->GetCurrentPatternAs(
                                            UIA_TextPatternId, IID_PPV_ARGS(&subTp))) &&
                                        subTp) {
                                        supported = true;
                                        if (ExtractSelectionFromTextPattern(
                                                subTp.get(), extractedWide, anchorRect,
                                                hasBoundingRects, truncatedAtLimit)) {
                                            extractedOk = true;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (!extractedOk && !isPassword) {
                if (TryExtractWin32EditSelection(hitPoint, targetPid, extractedWide, anchorRect,
                                                 truncatedAtLimit)) {
                    supported = true;
                    extractedOk = true;
                    hasBoundingRects = false;
                }
            }
            if (isPassword) {
                continue;
            }
            if (extractedOk && hasBoundingRects) {
                RECT inflated = anchorRect;
                ::InflateRect(&inflated, 120, 120);
                if (!::PtInRect(&inflated, job.ev.downPoint) &&
                    !::PtInRect(&inflated, job.ev.upPoint)) {
                    // Drag occurred far away from an existing residual selection
                    // (e.g. scrollbar or empty space drag).
                    continue;
                }
            }
        } else {
            // Hover: RangeFromPoint -> TextUnit_Word + bounding-rect hit check (§7.2 #4)
            {
                std::lock_guard lock(mutex_);
                if (waitingHoverLeaveWord_) {
                    continue;
                }
            }
            wil::com_ptr<IUIAutomationElement> elem;
            uia->ElementFromPoint(job.ev.upPoint, &elem);
            bool isPassword = false;
            auto tp = FindHoverTextPattern(uia.get(), elem.get(), targetPid, startTime, 24,
                                           isPassword);
            if (isPassword) {
                continue;
            }
            if (tp) {
                supported = true;
                wil::com_ptr<IUIAutomationTextRange> range;
                if (SUCCEEDED(tp->RangeFromPoint(job.ev.upPoint, &range)) && range) {
                    if (SUCCEEDED(range->ExpandToEnclosingUnit(TextUnit_Word))) {
                        SAFEARRAY* rectArr = nullptr;
                        std::vector<RECT> rects;
                        if (SUCCEEDED(range->GetBoundingRectangles(&rectArr)) && rectArr) {
                            RectsFromSafeArray(rectArr, rects);
                            ::SafeArrayDestroy(rectArr);
                        }
                        if (!rects.empty() && PointInAnyRect(job.ev.upPoint, rects, 3)) {
                            wil::unique_bstr bstr;
                            if (SUCCEEDED(range->GetText(256, &bstr)) && bstr) {
                                extractedWide.assign(bstr.get(), ::SysStringLen(bstr.get()));
                                anchorRect = UnionRects(rects);
                            }
                        }
                    }
                }
            }
        }

        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - startTime)
                                   .count();
        if (elapsedMs > kTimeoutMs || job.ev.generation < minValidGeneration_.load()) {
            continue;
        }

        const std::wstring trimmed = TrimOuterWhitespace(extractedWide);
        if (trimmed.empty()) {
            if (!supported && job.ev.kind == SelectionGestureKind::Drag) {
                if (job.ev.wasIBeamCursor && !nonTextUiControl) {
                    st::domain::log_warn(
                        "selection", "uia_unsupported",
                        "kind=drag app=" + targetAppLeaf + " elapsedMs=" + std::to_string(elapsedMs),
                        "unsupported_selection");
                    if (onUnsupported) {
                        onUnsupported(job.ev.kind, job.ev.generation, targetHwnd,
                                      job.ev.wasIBeamCursor);
                    }
                } else {
                    st::domain::log_debug(
                        "selection", "uia_non_text_ignored",
                        "kind=drag app=" + targetAppLeaf + " ibeam=" +
                            std::to_string(job.ev.wasIBeamCursor ? 1 : 0) + " elapsedMs=" +
                            std::to_string(elapsedMs));
                }
            }
            continue;
        }

        st::domain::log_debug(
            "selection", "uia_extracted",
            std::string("kind=") + (job.ev.kind == SelectionGestureKind::Drag ? "drag" : "hover") +
                " app=" + targetAppLeaf + " chars=" + std::to_string(trimmed.size()) +
                " elapsedMs=" + std::to_string(elapsedMs));

        const std::string textUtf8 = WideToUtf8(trimmed);
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard lock(mutex_);
            const bool within2s =
                (now - lastDedupeTime_) < std::chrono::seconds(2);
            if (within2s && lastDedupeHwnd_ == targetHwnd && lastDedupeText_ == textUtf8 &&
                lastDedupeLang_ == cfg.targetLanguage &&
                lastDedupeModelGen_ == cfg.modelConfigGeneration) {
                continue;
            }
            lastDedupeHwnd_ = targetHwnd;
            lastDedupeText_ = textUtf8;
            lastDedupeLang_ = cfg.targetLanguage;
            lastDedupeModelGen_ = cfg.modelConfigGeneration;
            lastDedupeTime_ = now;
            if (job.ev.kind == SelectionGestureKind::Hover) {
                lastHoverWordRect_ = anchorRect;
                waitingHoverLeaveWord_ = true;
            }
        }

        if (onExtracted) {
            ExtractedTextResult res;
            res.kind = job.ev.kind;
            res.generation = job.ev.generation;
            res.sourceHwnd = targetHwnd;
            res.textUtf8 = textUtf8;
            res.anchorRectPx = anchorRect;
            res.tooLongForCard = truncatedAtLimit || (trimmed.size() > kMaxCardTextChars);
            res.truncatedAtLimit = truncatedAtLimit || (trimmed.size() > kMaxCardTextChars);
            onExtracted(res);
        }
    }

    uia.reset();
    ::CoUninitialize();
}

}  // namespace st::platform::windows
