// MovesetEditorWindow.cpp
// UI layout mirrors OldTool (TKMovesets2):
//   Left panel  -- searchable move list
//   Right panel -- collapsible property sections per move
#include "moveset/editor/MovesetEditorWindow.h"
#include "GameStatic.h"
#include "moveset/labels/LabelDB.h"
#include "moveset/data/MovesetDataDict.h"
#include "moveset/data/CinematicPaths.h"
#include "moveset/data/EffectDB.h"
#include "moveset/labels/ProjectileFields.h"
#include "moveset/data/UePackageIndex.h"
#include "Config.h"
#include "moveset/data/EditorFieldLabel.h"
#include "moveset/labels/FieldTooltips.h"
#include "moveset/live/GameLiveEdit.h"
#include "moveset/live/MovesetInjector.h"
#include "moveset/live/MotbinLivePatch.h"
#include "moveset/data/KamuiHash.h"
#include "moveset/editor/ListKeybinds.h"
#include "LayoutStore.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include <cstdio>
#include <cstring>
#include <cctype>
#include <algorithm>
#include <windows.h>
#include <fstream>
#include <sstream>

extern ImFont* g_fontBold;
const int REQ_OPP_GROUNDED = 127; // Opponent is grounded (standing/crouching)
const int REQ_HEAT_AVAIL = 442; // Heat Available
const int REQ_AIRBORNE = 723; // Airborne Juggle
const int REQ_EXTENSION = 724; // Extension available (Juggle, Tornado)
const int REQ_IN_HEAT = 1028; // Player in heat

// -------------------------------------------------------------
// Helpers
// -------------------------------------------------------------
std::string getMoveName(MotbinData &data, int move_id)
{
    std::string moveName = "move_" + std::to_string(move_id);
    if (move_id < 0x8000)
    {
        if ((size_t)move_id < data.moves.size())
            moveName = data.moves[move_id].displayName;
    }
    else
    {
        uint32_t aliasIdx = move_id - 0x8000u;
        if (aliasIdx < data.originalAliases.size())
        {
            uint16_t res = data.originalAliases[aliasIdx];
            if ((size_t)res < data.moves.size())
                moveName = data.moves[res].displayName;
        }
    }
    return moveName;
}

bool hasReq(MotbinData &data, int index, uint32_t reqId)
{
    if (index < 0) return false;
    if (index >= data.requirementBlock.size()) return false;
    int req = data.requirementBlock[index].req;
    if (req == reqId) return true;
    index++;
    for (int i = index; i < data.requirementBlock.size(); i++)
    {
        req = data.requirementBlock[i].req;
        if (req == GameStatic::Get().data.reqListEnd) break;
        if (req == reqId) return true;
    }
    return false;
}

// -------------------------------------------------------------
//  List-action enum + generic +button popup helper
// -------------------------------------------------------------

enum class ListAction { None, Insert, Duplicate, Remove, MoveUp, MoveDown };

struct RowResult { ListAction act = ListAction::None; bool insertAfter = false; };

// Shared height for list rows that carry per-row action buttons. Callers pass this as the
// Selectable height so the row is exactly as tall as the buttons (prevents the buttons /
// highlight from bleeding into the rows above and below).
static float ListRowHeight() { return ImGui::GetTextLineHeight() + 4.0f; }

// Draggable vertical splitter bar. Call on the same line, between the left panel's EndChild
// and the right panel's BeginChild. Adjusts *leftW by the horizontal drag, clamped so the left
// panel stays >= minLeft and the remaining space stays >= minRight. Shows a resize cursor and a
// subtle highlight while hovered/active.
static void VSplitter(const char* id, float* leftW, float minLeft, float minRight)
{
    const float thickness = 6.0f;
    ImGui::SameLine(0.0f, 0.0f);
    float availY = ImGui::GetContentRegionAvail().y;
    ImGui::InvisibleButton(id, ImVec2(thickness, availY > 1.0f ? availY : 1.0f));
    if (ImGui::IsItemActive())
        *leftW += ImGui::GetIO().MouseDelta.x;
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        ImU32 col = ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_SeparatorActive
                                                             : ImGuiCol_SeparatorHovered);
        ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), col);
    }
    // Clamp against the space available on this row (measured before the left panel).
    float rowW = ImGui::GetContentRegionAvail().x + *leftW + thickness;  // approx total row width
    float maxLeft = rowW - minRight - thickness;
    if (*leftW < minLeft) *leftW = minLeft;
    if (maxLeft > minLeft && *leftW > maxLeft) *leftW = maxLeft;
    ImGui::SameLine(0.0f, 0.0f);
}

// Per-row list controls. Call immediately after a row's Selectable (which must use
// ImGuiSelectableFlags_AllowOverlap), inside PushID(row)/PopID(). Renders:
//   - a right-click context menu with "Insert Before / Insert After"
//   - right-aligned action buttons  [ ^ ] [ v ] [ D ] [ X ]  (up / down / duplicate / remove)
// Boundary flags disable illegal operations. Terminator rows show no buttons.
// Draws the right-aligned [ ^ ][ v ][ D ][ X ] action buttons on the current line and records
// the chosen action into `r`. Shared by ListRow (Selectable lists) and ListRowCard (card lists).
// Must be called with a unique ID scope (either a per-row PushID or a distinct child window),
// or the button IDs will collide between rows.
static void ListRowButtons(RowResult& r, bool canUp, bool canDown, bool allowDup, bool allowDel)
{
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3.0f, 2.0f));
    const float  rowH = ListRowHeight();          // buttons exactly fill the row height
    const ImVec2 bs(rowH + 4.0f, rowH);
    const float  sp = 2.0f;
    const float  rmargin = 5.0f;             // gap from the column's right edge
    const float  total = 4 * bs.x + 3 * sp;
    ImGui::SameLine();
    float rightX = ImGui::GetWindowContentRegionMax().x - total - rmargin;
    ImGui::SetCursorPosX(rightX > 0.0f ? rightX : 0.0f);

    auto slot = [&](const char* glyph, const char* id, bool enabled, ListAction a, const ImVec4* btnCol) {
        char full[24];
        if (!enabled) {
            // Opaque empty button frame (not the translucent BeginDisabled look).
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::Dummy(bs);
            ImU32 c = ImGui::GetColorU32(ImVec4(0.20f, 0.20f, 0.24f, 1.0f));
            ImGui::GetWindowDrawList()->AddRectFilled(
                p, ImVec2(p.x + bs.x, p.y + bs.y), c, ImGui::GetStyle().FrameRounding);
            return;
        }
        snprintf(full, sizeof(full), "%s##%s", glyph, id);
        if (btnCol) {
            ImGui::PushStyleColor(ImGuiCol_Button,        *btnCol);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(btnCol->x + 0.2f, btnCol->y + 0.1f, btnCol->z + 0.1f, 1.0f));
        }
        if (ImGui::Button(full, bs)) r.act = a;
        if (btnCol) ImGui::PopStyleColor(2);
    };
    const ImVec4 red(0.55f, 0.12f, 0.12f, 1.0f);
    slot("^", "ru", canUp,    ListAction::MoveUp,    nullptr); ImGui::SameLine(0, sp);
    slot("v", "rd", canDown,  ListAction::MoveDown,  nullptr); ImGui::SameLine(0, sp);
    slot("D", "rc", allowDup, ListAction::Duplicate, nullptr); ImGui::SameLine(0, sp);
    slot("X", "rx", allowDel, ListAction::Remove,    &red);
    ImGui::PopStyleVar(1);
}

// Applies a keyboard-shortcut action to `r` when this row is the keyboard target: it is the
// selected row, its list window is focused (blocks presses from other windows / other programs)
// AND hovered (disambiguates multiple lists inside one sub-window), and no text field is active.
// Boundary flags gate the same way as the buttons; a chosen button action takes precedence.
static void ListRowKeys(RowResult& r, bool isSelected, bool canUp, bool canDown,
                        bool allowDup, bool allowDel, bool canInsBefore, bool canInsAfter)
{
    if (!isSelected || r.act != ListAction::None) return;
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) return;
    if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) return;
    if (ImGui::GetIO().WantTextInput) return;
    const ListKeybinds& kb = ListKeybinds::Get();
    if      (allowDel && kb.Pressed(ListShortcut::Remove))    r.act = ListAction::Remove;
    else if (allowDup && kb.Pressed(ListShortcut::Duplicate)) r.act = ListAction::Duplicate;
    else if (canUp    && kb.Pressed(ListShortcut::MoveUp))    r.act = ListAction::MoveUp;
    else if (canDown  && kb.Pressed(ListShortcut::MoveDown))  r.act = ListAction::MoveDown;
    else if (kb.Pressed(ListShortcut::Insert)) {
        if      (canInsAfter)  { r.act = ListAction::Insert; r.insertAfter = true; }
        else if (canInsBefore) { r.act = ListAction::Insert; r.insertAfter = false; }
    }
}

// insertOnly: top-level / master lists don't carry per-row action buttons. Instead the full set
// of operations lives in the right-click context menu, and these rows take NO keyboard shortcuts
// (shortcuts are reserved for rows that show buttons). isTerm rows also carry no buttons/keyboard.
static RowResult ListRow(bool isTerm, bool canUp, bool canDown, bool allowDup, bool allowDel,
                         bool canInsBefore, bool canInsAfter, bool kbSelected = false,
                         bool insertOnly = false)
{
    RowResult r;
    if (ImGui::BeginPopupContextItem("##rowctx"))
    {
        ImGui::BeginDisabled(!canInsBefore);
        if (ImGui::MenuItem("Insert Before")) { r.act = ListAction::Insert; r.insertAfter = false; }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!canInsAfter);
        if (ImGui::MenuItem("Insert After"))  { r.act = ListAction::Insert; r.insertAfter = true; }
        ImGui::EndDisabled();
        // Top-level (insert-only) rows expose the remaining operations here (no buttons for them).
        if (insertOnly && !isTerm)
        {
            ImGui::Separator();
            ImGui::BeginDisabled(!allowDup);
            if (ImGui::MenuItem("Duplicate")) r.act = ListAction::Duplicate;
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!canUp);
            if (ImGui::MenuItem("Move Up"))   r.act = ListAction::MoveUp;
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!canDown);
            if (ImGui::MenuItem("Move Down")) r.act = ListAction::MoveDown;
            ImGui::EndDisabled();
            ImGui::Separator();
            ImGui::BeginDisabled(!allowDel);
            if (ImGui::MenuItem("Remove"))    r.act = ListAction::Remove;
            ImGui::EndDisabled();
        }
        ImGui::EndPopup();
    }
    if (isTerm || insertOnly)
        return r;   // no buttons and no keyboard shortcuts for these rows
    ListRowButtons(r, canUp, canDown, allowDup, allowDel);
    ListRowKeys(r, kbSelected, canUp, canDown, allowDup, allowDel, canInsBefore, canInsAfter);
    return r;
}

// Card-style variant: draws the action buttons on the current line (typically the card's "#N"
// header row) and attaches a window-scoped right-click "Insert Before / After" menu. Call once
// inside each card's child window; the distinct child window supplies the ID scope.
static RowResult ListRowCard(bool canUp, bool canDown, bool allowDup, bool allowDel,
                             bool canInsBefore, bool canInsAfter, bool kbSelected = false)
{
    RowResult r;
    ListRowButtons(r, canUp, canDown, allowDup, allowDel);
    if (ImGui::BeginPopupContextWindow("##cardctx"))
    {
        ImGui::BeginDisabled(!canInsBefore);
        if (ImGui::MenuItem("Insert Before")) { r.act = ListAction::Insert; r.insertAfter = false; }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!canInsAfter);
        if (ImGui::MenuItem("Insert After"))  { r.act = ListAction::Insert; r.insertAfter = true; }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    ListRowKeys(r, kbSelected, canUp, canDown, allowDup, allowDel, canInsBefore, canInsAfter);
    return r;
}

// Swap an inner item with its neighbour within the SAME 2-level list (single step).
// The list start index is unchanged, so no reference fixup is needed. `gc` includes the
// [END] terminator (real items are indices 0..gc-2). Returns the new inner index, or -1
// if the move is out of range (top/bottom of the list, or onto the terminator).
template<class T>
static int ReorderInnerSwap(std::vector<T>& blk, uint32_t gf, uint32_t gc, int inner, int dir)
{
    int ni = inner + dir;
    if (ni < 0 || ni >= (int)gc - 1) return -1;   // gc-1 = terminator
    if ((uint32_t)(gf + inner) >= blk.size() || (uint32_t)(gf + ni) >= blk.size()) return -1;
    std::swap(blk[gf + inner], blk[gf + (uint32_t)ni]);
    return ni;
}

// No-op fixup/count for 2-level lists that no other block references (e.g. parryable moves):
// reorder / insert / remove need no reference maintenance.
static void     NoRefFixup(MotbinData&, uint32_t, bool, bool) {}
static uint32_t NoRefCount(const MotbinData&, uint32_t) { return 0; }

// Applies a deferred per-row action to a 2-level inner list. `innerSel` is the selection
// index within the list, `gf`/`gc` the list start / count (gc includes the terminator).
// Insert honours before/after; Duplicate copies after; Remove confirms only when the item
// is still referenced; Move swaps within the list. Returns true if the block changed this
// frame (caller should recompute its groups). Removal via the confirm popup returns false
// (the change happens next frame when the user confirms).
template<class T>
static bool ApplyRowAction2Level(
    MovesetEditorWindow* win, MotbinData& data, bool& dirty, int& innerSel,
    std::vector<T>& block, uint32_t gf, uint32_t gc,
    ListAction act, int rowK, bool insAfter,
    void(*fixup)(MotbinData&, uint32_t, bool, bool),
    uint32_t(*count)(const MotbinData&, uint32_t),
    const T& newItem, const char* typeName,
    MovesetEditorWindow::LiveTouch liveKind = MovesetEditorWindow::LiveTouch::None)
{
    uint32_t idx = gf + (uint32_t)rowK;
    if (act == ListAction::Insert) {
        uint32_t pos = insAfter ? idx + 1 : idx;
        block.insert(block.begin() + pos, newItem);
        fixup(data, pos, true, (pos == gf));
        innerSel = (int)(pos - gf); dirty = true;
        if (win) win->DisableLiveEditing();
        return true;
    }
    if (act == ListAction::Duplicate) {
        uint32_t pos = idx + 1;
        block.insert(block.begin() + pos, block[idx]);
        fixup(data, pos, true, false);
        innerSel = (int)(pos - gf); dirty = true;
        if (win) win->DisableLiveEditing();
        return true;
    }
    if (act == ListAction::Remove) {
        uint32_t cai = idx;
        bool keepRefs = (cai == gf) && (gc >= 3);
        uint32_t refs = keepRefs ? 0 : count(data, cai);
        std::vector<T>* bp = &block; int* sp = &innerSel; bool* dp = &dirty; MotbinData* mp = &data;
        auto doRem = [bp, sp, dp, mp, cai, keepRefs, fixup, win]() {
            fixup(*mp, cai, false, keepRefs);
            bp->erase(bp->begin() + cai);
            if (*sp > 0) (*sp)--;
            *dp = true;
            if (win) win->DisableLiveEditing();
        };
        if (refs > 0) {
            snprintf(win->m_removeConfirm.message, sizeof(win->m_removeConfirm.message),
                     "%s at index %u is referenced by %u location(s).\nRemove anyway?", typeName, cai, refs);
            win->m_removeConfirm.onConfirm = doRem;
            win->m_removeConfirm.callerViewportId = ImGui::GetWindowViewport()->ID;
            win->m_removeConfirm.pending = true;
            return false;
        }
        doRem(); return true;
    }
    if (act == ListAction::MoveUp || act == ListAction::MoveDown) {
        int ni = ReorderInnerSwap(block, gf, gc, rowK, act == ListAction::MoveUp ? -1 : 1);
        if (ni >= 0) {
            innerSel = ni; dirty = true;
            if (win && liveKind != MovesetEditorWindow::LiveTouch::None)
                win->QueueLiveTouch(liveKind, gf + (uint32_t)rowK, gf + (uint32_t)ni);
            return true;
        }
    }
    return false;
}

// Applies a deferred per-row action to a FLAT (single-level, individually-referenced) list.
// Insert honours before/after; Duplicate copies after; Remove confirms when referenced; Move
// swaps adjacent items AND swaps their references (swapRefs) so dependents follow. fixup/count/
// swapRefs may be null for unreferenced lists. Returns true if the block changed this frame.
template<class T>
static bool ApplyRowActionFlat(
    MovesetEditorWindow* win, MotbinData& data, bool& dirty, int& sel,
    std::vector<T>& block, ListAction act, int rowK, bool insAfter,
    void(*fixup)(MotbinData&, uint32_t, bool),
    uint32_t(*count)(const MotbinData&, uint32_t),
    void(*swapRefs)(MotbinData&, uint32_t, uint32_t),
    const T& newItem, const char* typeName,
    MovesetEditorWindow::LiveTouch liveKind = MovesetEditorWindow::LiveTouch::None)
{
    int n = (int)block.size();
    uint32_t idx = (uint32_t)rowK;
    if (act == ListAction::Insert) {
        uint32_t pos = insAfter ? idx + 1 : idx;
        if (pos > (uint32_t)n) pos = (uint32_t)n;
        block.insert(block.begin() + pos, newItem);
        if (fixup) fixup(data, pos, true);
        sel = (int)pos; dirty = true;
        if (win) win->DisableLiveEditing();
        return true;
    }
    if (act == ListAction::Duplicate) {
        uint32_t pos = idx + 1;
        block.insert(block.begin() + pos, block[idx]);
        if (fixup) fixup(data, pos, true);
        sel = (int)pos; dirty = true;
        if (win) win->DisableLiveEditing();
        return true;
    }
    if (act == ListAction::Remove) {
        uint32_t cai = idx;
        uint32_t refs = count ? count(data, cai) : 0;
        std::vector<T>* bp = &block; int* sp = &sel; bool* dp = &dirty; MotbinData* mp = &data;
        auto doRem = [bp, sp, dp, mp, cai, fixup, win]() {
            if (fixup) fixup(*mp, cai, false);
            bp->erase(bp->begin() + cai);
            if (*sp > 0) (*sp)--;
            *dp = true;
            if (win) win->DisableLiveEditing();
        };
        if (refs > 0) {
            snprintf(win->m_removeConfirm.message, sizeof(win->m_removeConfirm.message),
                     "%s at index %u is referenced by %u location(s).\nRemove anyway?", typeName, cai, refs);
            win->m_removeConfirm.onConfirm = doRem;
            win->m_removeConfirm.callerViewportId = ImGui::GetWindowViewport()->ID;
            win->m_removeConfirm.pending = true;
            return false;
        }
        doRem(); return true;
    }
    if (act == ListAction::MoveUp || act == ListAction::MoveDown) {
        int ni = rowK + (act == ListAction::MoveUp ? -1 : 1);
        if (ni < 0 || ni >= n) return false;
        std::swap(block[rowK], block[ni]);
        if (swapRefs) swapRefs(data, (uint32_t)rowK, (uint32_t)ni);
        sel = ni; dirty = true;
        if (win && liveKind != MovesetEditorWindow::LiveTouch::None)
            win->QueueLiveTouch(liveKind, (uint32_t)rowK, (uint32_t)ni);
        return true;
    }
    return false;
}

// Right-click context menu for a top-level (outer) 2-level list — replaces the old "+" header
// button. Offers Insert / Duplicate / Remove of a whole sub-list. Call once per outer row, right
// after its Selectable, inside PushID(row); the caller selects the right-clicked row so the
// Duplicate/Remove operate on it. Returns the chosen action (None if the menu wasn't used).
static ListAction OuterListContextMenu(const char* typeName)
{
    ListAction act = ListAction::None;
    if (ImGui::BeginPopupContextItem("##outerctx"))
    {
        char lbl[128];
        snprintf(lbl, sizeof(lbl), "Insert New %s", typeName);
        if (ImGui::MenuItem(lbl)) act = ListAction::Insert;
        snprintf(lbl, sizeof(lbl), "Duplicate %s", typeName);
        if (ImGui::MenuItem(lbl)) act = ListAction::Duplicate;
        ImGui::Separator();
        snprintf(lbl, sizeof(lbl), "Remove %s", typeName);
        if (ImGui::MenuItem(lbl)) act = ListAction::Remove;
        ImGui::EndPopup();
    }
    return act;
}

// Background (empty-area) right-click menu for an outer list — lets the user append a new sub-list
// even when no row exists / is under the cursor. Returns Insert if chosen. `bgId` must be unique.
static ListAction OuterListBgMenu(const char* bgId, const char* typeName)
{
    ListAction act = ListAction::None;
    if (ImGui::BeginPopupContextWindow(bgId, ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
    {
        char lbl[128];
        snprintf(lbl, sizeof(lbl), "Insert New %s", typeName);
        if (ImGui::MenuItem(lbl)) act = ListAction::Insert;
        ImGui::EndPopup();
    }
    return act;
}


// -------------------------------------------------------------
//  Construction
// -------------------------------------------------------------

MovesetEditorWindow::MovesetEditorWindow(const std::string& folderPath,
                                         const std::string& movesetName,
                                         int uid)
{
    m_data = LoadMotbin(folderPath);
    LoadEditorDatas();
    TryInitAnimNameDB();

    m_movesetName = movesetName;
    m_uid         = uid;

    char buf[256];
    snprintf(buf, sizeof(buf), "%s  -  Moveset Editor##msed%d",
             movesetName.c_str(), uid);
    m_windowTitle = buf;

    // Pre-create AnimMgr instance so anmbin can be parsed on first access.
    // Callbacks and member pointers are set in SetD3DContext(), which runs after
    // this object has been moved into its final location in the editor window list.
    m_animMgr = std::make_unique<AnimationManagerWindow>(
                    m_data.folderPath, m_movesetName, m_uid);
    // m_animMgrVisible remains false — window won't render until user opens it
}

// -------------------------------------------------------------
//  SetD3DContext
// -------------------------------------------------------------

void MovesetEditorWindow::SetD3DContext(ID3D11Device* dev, ID3D11DeviceContext* ctx)
{
    m_d3dDev = dev;
    m_d3dCtx = ctx;
    if (m_animMgr) {
        // Complete AnimMgr setup here — after MovesetEditorWindow has been moved
        // into its final location, so 'this' and all member addresses are stable.
        {
            std::vector<uint32_t> keys;
            keys.reserve(m_data.moves.size());
            for (const auto& mv : m_data.moves) keys.push_back(mv.anim_key);
            m_animMgr->SetMotbinAnimKeys(keys);
        }
        m_animMgr->SetAnimNameDB(&m_animNameDB);
        m_animMgr->SetCharaCode(m_data.charaCode);
        m_animMgr->SetMoves(&m_data.moves);
        m_animMgr->SetOnAnimAdded([this](int /*cat*/, const std::string& name, uint32_t crc32) {
            m_animNameDB.AddEntry(m_data.folderPath, name, crc32);
        });
        m_animMgr->SetOnAnimRemoved([this](int cat, int poolIdx, uint32_t /*removedHash*/,
                                           const std::vector<uint32_t>& linkedKeys,
                                           bool stillPresent,
                                           const std::unordered_set<uint32_t>& poolHashes0) {
            auto isLinked = [&](uint32_t k) {
                return std::find(linkedKeys.begin(), linkedKeys.end(), k) != linkedKeys.end();
            };
            bool movesChanged = false;
            if (!stillPresent)
            {
                // Fullbody: repoint moves that played the removed animation to the first move
                // that doesn't (normally move 0 -- a safe, always-present fallback that matches
                // the anmbin-side repoint) instead of leaving a broken key.
                // Other categories are referenced through key slots, already repointed in the anmbin.
                if (cat == 0)
                {
                    uint32_t fallback = 0u;
                    for (const auto& mv : m_data.moves)
                        if (!isLinked(mv.anim_key)) { fallback = mv.anim_key; break; }
                    for (auto& mv : m_data.moves)
                        if (isLinked(mv.anim_key)) { mv.anim_key = fallback; movesChanged = true; }
                    // Keep the manager's move-key snapshot paired with the repointed anmbin slots.
                    m_animMgr->ReplaceMotbinAnimKeys(linkedKeys, fallback);
                }
                // Drop the removed animation's names so they can't linger and tangle a re-add.
                for (uint32_t k : linkedKeys)
                    m_animNameDB.RemoveKey(m_data.folderPath, k);
            }
            // Fullbody names "anim_<code>_N" are resolved by pool index at save time; every entry
            // after the removed one moved down by one, so re-index them (else each would resolve
            // to its neighbour on the next save).
            if (cat == 0)
                m_animNameDB.ShiftIndexNamesAfterRemoval(m_data.folderPath, poolIdx, poolHashes0);

            if (movesChanged) m_dirty = true;
            m_animKeyBufIdx = -1;   // force the move-detail anim field to re-read
        });
        m_animMgr->SetOnAnimRenamed([this](uint32_t key, const std::string& newName) {
            // Rename keeps the anim_key, so referencing moves stay valid; only the
            // displayed name changes. Invalidate the cached buffer so it refreshes.
            std::string oldName = m_animNameDB.AnimKeyToName(key);
            if (oldName.empty())
                m_animNameDB.AddEntry(m_data.folderPath, newName, key);
            else
                m_animNameDB.Rename(m_data.folderPath, oldName, newName);
            m_animKeyBufIdx = -1;
        });
        if (dev && ctx)
            m_animMgr->SetD3DContext(dev, ctx);
    }
}

// -------------------------------------------------------------
//  Main render
// -------------------------------------------------------------

// Section width accessor: first access seeds the value from the remembered layout (LayoutStore),
// then the drag-splitter mutates it live; PersistLayout() writes it back each frame.
float& MovesetEditorWindow::SectionW(const char* key, float defaultW)
{
    auto it = m_sectionW.find(key);
    if (it == m_sectionW.end())
        it = m_sectionW.emplace(key, LayoutStore::Get().GetSec(key, defaultW)).first;
    return it->second;
}

// Push the live section widths and sub-window sizes into LayoutStore (in-memory). The file is
// written by App on editor close / app exit. Called once per frame at the end of Render().
void MovesetEditorWindow::PersistLayout()
{
    LayoutStore& ls = LayoutStore::Get();
    for (const auto& kv : m_sectionW)
        ls.SetSec(kv.first, kv.second);

    static const struct { const char* title; const char* key; } kWins[] = {
        {"Requirements##blkwin",    "Requirements"},
        {"Cancels##blkwin",         "Cancels"},
        {"Hit Conditions##blkwin",  "HitConditions"},
        {"Reaction Lists##blkwin",  "Reactions"},
        {"Pushbacks##blkwin",       "Pushbacks"},
        {"Voiceclips##blkwin",      "Voiceclips"},
        {"Properties##blkwin",      "Properties"},
        {"Throws##blkwin",          "Throws"},
        {"Projectiles##blkwin",     "Projectiles"},
        {"Input Sequences##blkwin", "InputSequences"},
        {"Parryable Moves##blkwin", "ParryableMoves"},
        {"Movelist Editor##blkwin", "Movelist"},
    };
    for (const auto& w : kWins) {
        std::string full = WinId(w.title);
        if (ImGuiWindow* iw = ImGui::FindWindowByName(full.c_str()))
            if (iw->WasActive && iw->Size.x > 1.0f && iw->Size.y > 1.0f)
                ls.SetWin(w.key, iw->Size);
    }
}

bool MovesetEditorWindow::Render()
{
    if (!m_open) return false;

    // On first render: position just outside the main viewport so ImGui promotes
    // this window to a secondary viewport (independent OS window) immediately.
    // ImGuiCond_FirstUseEver means imgui.ini saves the user's chosen position after that.
    if (m_firstFrame)
    {
        m_firstFrame   = false;
        m_pendingFocus = true;
        const ImGuiViewport* mv = ImGui::GetMainViewport();
        // ImGuiCond_Always: override any imgui.ini saved position so the editor
        // always opens outside the main OS window and becomes a secondary viewport.
        ImGui::SetNextWindowPos(
            ImVec2(mv->Pos.x + mv->Size.x + 20.0f, mv->Pos.y + 60.0f),
            ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(1280.0f, 800.0f), ImGuiCond_Always);
    }
    else
    {
        ImGui::SetNextWindowSize(ImVec2(1280.0f, 800.0f), ImGuiCond_FirstUseEver);
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(640.0f, 420.0f), ImVec2(FLT_MAX, FLT_MAX));

    if (m_pendingMoveX >= 0.f)
    {
        ImGui::SetNextWindowPos(ImVec2(m_pendingMoveX, m_pendingMoveY), ImGuiCond_Always);
        m_pendingMoveX = m_pendingMoveY = -1.f;
    }

    constexpr ImGuiWindowFlags kWinFlags =
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_MenuBar;

    // Use a local copy so we can detect when the X button is clicked
    bool windowOpen = true;
    if (!ImGui::Begin(m_windowTitle.c_str(), &windowOpen, kWinFlags))
    {
        if (!windowOpen) RequestClose();
        ImGui::End();
        // Still render overlays so popups survive window collapse/minimize.
        RenderSavePopups();
        RenderCloseConfirmModal();
        RenderImportAlertModal();
        RenderRemoveConfirmModal();
        return m_open;
    }
    if (!windowOpen) RequestClose();

    // Track which viewport this window is in so popups can be shown in the same OS window.
    m_viewportId = ImGui::GetWindowViewport()->ID;

    // Retry every frame until the secondary viewport OS window is actually created
    // (PlatformHandle becomes non-null). On first editor open this can take several
    // frames; with an existing editor it's usually ready by frame 2.
    if (m_pendingFocus)
    {
        HWND edHwnd = static_cast<HWND>(ImGui::GetWindowViewport()->PlatformHandle);
        if (edHwnd)
        {
            m_pendingFocus = false;
            HWND mainHwnd  = static_cast<HWND>(ImGui::GetMainViewport()->PlatformHandle);

            // Capture main window position before minimizing
            RECT mainRect = {};
            if (mainHwnd) ::GetWindowRect(mainHwnd, &mainRect);

            ::ShowWindow(edHwnd, SW_SHOW);
            ::SetForegroundWindow(edHwnd);

            // Flash taskbar button until the editor receives focus
            FLASHWINFO fi = {};
            fi.cbSize    = sizeof(fi);
            fi.hwnd      = edHwnd;
            fi.dwFlags   = FLASHW_ALL | FLASHW_TIMERNOFG;
            fi.uCount    = 0;
            fi.dwTimeout = 0;
            ::FlashWindowEx(&fi);

            if (mainHwnd) ::ShowWindow(mainHwnd, SW_MINIMIZE);

            // Schedule move to where the main window was via ImGui next frame
            // (direct SetWindowPos bypasses ImGui viewport tracking → broken mouse input)
            if (mainHwnd && (mainRect.right > mainRect.left))
            {
                m_pendingMoveX = (float)mainRect.left;
                m_pendingMoveY = (float)mainRect.top;
            }
        }
    }

    if (!m_data.loaded)
    {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
                           "Failed to load: %s", m_data.errorMsg.c_str());
        ImGui::End();
        RenderSavePopups();
        RenderCloseConfirmModal();
        RenderImportAlertModal();
        RenderRemoveConfirmModal();
        return m_open;
    }

    // Keyboard shortcuts (only when this window or its children have focus)
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
    {
        if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
            SaveToFile();
    }

    // -- Menu bar ------------------------------------------------
    RenderMenuBar();

    // -- Two-panel split ----------------------------------
    const float listW = 250.0f;

    ImGui::BeginChild("##mew_list", ImVec2(listW, 0.0f), true,
                      ImGuiWindowFlags_NoScrollbar);
    RenderMoveList();
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("##mew_props", ImVec2(0.0f, 0.0f), true,
                      ImGuiWindowFlags_HorizontalScrollbar);
    if (m_selectedIdx >= 0 &&
        m_selectedIdx < static_cast<int>(m_data.moves.size()))
    {
        RenderMoveProperties(m_selectedIdx);
    }
    else
    {
        const float ch = ImGui::GetContentRegionAvail().y;
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ch * 0.45f);
        const float cw = ImGui::GetContentRegionAvail().x;
        const char* hint = "Select a move from the list.";
        ImGui::SetCursorPosX((cw - ImGui::CalcTextSize(hint).x) * 0.5f);
        ImGui::TextDisabled("%s", hint);
    }
    ImGui::EndChild();

    ImGui::End();

    RenderReqViewWindow();
    RenderExtradataViewWindow();

    RenderSubWin_Requirements();
    RenderSubWin_Cancels();
    RenderSubWin_HitConditions();
    RenderSubWin_ReactionLists();
    RenderSubWin_Pushbacks();
    RenderSubWin_Voiceclips();
    RenderSubWin_Properties();
    RenderSubWin_Throws();
    RenderSubWin_Projectiles();
    RenderSubWin_InputSequences();
    RenderSubWin_ParryableMoves();
    RenderSubWin_Dialogues();
    RenderSubWin_Cinematics();
    RenderSubWin_ReferenceFinder();
    RenderSubWin_Movelist();
    RenderCommandCreator();

    // Animation Manager
    if (m_animMgr && m_animMgrVisible)
    {
        if (!m_animMgr->Render())
            m_animMgrVisible = false;  // closed via X; keep instance alive for data lookups
    }

    // Overlay-style dialogs rendered LAST so they appear on top of all sub-windows.
    RenderSavePopups();
    RenderCloseConfirmModal();
    RenderImportAlertModal();
    RenderRemoveConfirmModal();

    // Push any queued field edits into the injected motbin.
    FlushLiveTouch();

    // Capture the live sub-window sizes / section widths into LayoutStore (persisted on close).
    PersistLayout();

    return m_open;
}

// -------------------------------------------------------------
//  Remove-confirmation modal + [END]-insert-blocked popup
// -------------------------------------------------------------

void MovesetEditorWindow::RenderRemoveConfirmModal()
{
    // Nothing pending or showing → nothing to do.
    if (!m_removeConfirm.pending && !m_removeConfirm.showing &&
        !m_endInsertBlocked       && !m_showInsertBlocked)
        return;

    // Prefer the viewport of the sub-window that triggered the dialog;
    // fall back to the main editor viewport, then the host viewport.
    ImGuiViewport* edVp = nullptr;
    if ((m_removeConfirm.showing || m_removeConfirm.pending) && m_removeConfirm.callerViewportId != 0)
        edVp = ImGui::FindViewportByID(m_removeConfirm.callerViewportId);
    else if ((m_showInsertBlocked || m_endInsertBlocked) && m_insertBlockedViewportId != 0)
        edVp = ImGui::FindViewportByID(m_insertBlockedViewportId);
    if (!edVp && m_viewportId != 0)
        edVp = ImGui::FindViewportByID(m_viewportId);
    if (!edVp) edVp = ImGui::GetMainViewport();
    const ImVec2 vpPos  = edVp->Pos;
    const ImVec2 vpSize = edVp->Size;
    const ImVec2 center(vpPos.x + vpSize.x * 0.5f, vpPos.y + vpSize.y * 0.5f);

    // A 1×1 off-screen window on the correct viewport acts as the popup owner.
    // BeginPopupModal must be called from inside a Begin/End scope.
    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar     | ImGuiWindowFlags_NoResize    |
        ImGuiWindowFlags_NoMove         | ImGuiWindowFlags_NoDocking   |
        ImGuiWindowFlags_NoSavedSettings| ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoNav          | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoBackground   | ImGuiWindowFlags_NoMouseInputs;
    ImGui::SetNextWindowViewport(edVp->ID);
    ImGui::SetNextWindowPos(ImVec2(vpPos.x - 100.f, vpPos.y - 100.f));
    ImGui::SetNextWindowSize(ImVec2(1.f, 1.f));
    ImGui::Begin(WinId("##dlg_host").c_str(), nullptr, kHostFlags);

    // Convert one-frame triggers → open the matching popup (same frame = immediate open).
    if (m_removeConfirm.pending) {
        ImGui::OpenPopup(WinId("##rm_confirm").c_str());
        m_removeConfirm.pending = false;
        m_removeConfirm.showing = true;
    }
    if (m_endInsertBlocked) {
        ImGui::OpenPopup(WinId("##ins_blocked").c_str());
        m_endInsertBlocked      = false;
        m_showInsertBlocked     = true;
    }

    const float pad   = ImGui::GetStyle().WindowPadding.x;
    const float lineH = ImGui::GetTextLineHeightWithSpacing();

    constexpr ImGuiWindowFlags kDlgFlags =
        ImGuiWindowFlags_NoTitleBar     | ImGuiWindowFlags_NoResize    |
        ImGuiWindowFlags_NoMove         | ImGuiWindowFlags_NoDocking   |
        ImGuiWindowFlags_NoSavedSettings| ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoNav;

    // ── Remove-confirmation modal ─────────────────────────────────────────
    {
        const float msgW = ImGui::CalcTextSize(m_removeConfirm.message, nullptr, false, 280.f).x;
        const float boxW = (msgW > 220.f ? msgW : 220.f) + pad * 2.f + 8.f;
        const float msgH = ImGui::CalcTextSize(m_removeConfirm.message, nullptr, false, 280.f).y;
        const float boxH = msgH + lineH * 2.f + pad * 2.f + 8.f;
        ImGui::SetNextWindowViewport(edVp->ID);
        ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(boxW, boxH), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.96f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
        ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.f, 0.f, 0.f, 0.28f));
        if (ImGui::BeginPopupModal(WinId("##rm_confirm").c_str(), nullptr, kDlgFlags))
        {
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            ImGui::SetCursorPosY(ImGui::GetStyle().WindowPadding.y + 4.f);
            ImGui::TextWrapped("%s", m_removeConfirm.message);
            ImGui::Spacing();
            if (ImGui::Button("Remove", ImVec2(100, 0)))
            {
                if (m_removeConfirm.onConfirm) m_removeConfirm.onConfirm();
                m_removeConfirm = {};
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(100, 0)))
            {
                m_removeConfirm = {};
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        else
        {
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            // Popup closed externally (e.g. ESC key) → clear state.
            if (m_removeConfirm.showing)
                m_removeConfirm = {};
        }
    }

    // ── "Cannot insert at [END]" modal ───────────────────────────────────
    {
        const char* msg  = "Cannot insert at an [END] item.";
        const float boxW = ImGui::CalcTextSize(msg).x + pad * 2.f + 16.f;
        const float boxH = lineH * 2.f + pad * 2.f + 8.f;
        ImGui::SetNextWindowViewport(edVp->ID);
        ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(boxW, boxH), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.96f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
        ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.f, 0.f, 0.f, 0.28f));
        if (ImGui::BeginPopupModal(WinId("##ins_blocked").c_str(), nullptr, kDlgFlags))
        {
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            ImGui::SetCursorPosY(ImGui::GetStyle().WindowPadding.y + 4.f);
            ImGui::TextUnformatted(msg);
            ImGui::Spacing();
            if (ImGui::Button("Close", ImVec2(80, 0)))
            {
                m_showInsertBlocked       = false;
                m_insertBlockedViewportId = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        else
        {
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            if (m_showInsertBlocked) { m_showInsertBlocked = false; m_insertBlockedViewportId = 0; }
        }
    }

    ImGui::End(); // ##dlg_host
}

// -------------------------------------------------------------
//  Requirement viewer floating window
// -------------------------------------------------------------

void MovesetEditorWindow::RenderReqViewWindow()
{
    if (!m_reqView.open) return;

    ImGui::SetNextWindowSize(ImVec2(280.0f, 220.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(WinId("Requirements##reqviewer").c_str(), &m_reqView.open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    {
        if (m_reqView.reqs.empty())
        {
            ImGui::TextDisabled("(no requirements)");
        }
        else
        {
            constexpr ImGuiTableFlags kFlags =
                ImGuiTableFlags_BordersInnerH |
                ImGuiTableFlags_RowBg         |
                ImGuiTableFlags_SizingFixedFit;

            if (ImGui::BeginTable("##reqtbl", 3, kFlags))
            {
                ImGui::TableSetupColumn("#",     ImGuiTableColumnFlags_WidthFixed,  28.0f);
                ImGui::TableSetupColumn("req",   ImGuiTableColumnFlags_WidthFixed,  80.0f);
                ImGui::TableSetupColumn("param", ImGuiTableColumnFlags_WidthFixed,  80.0f);
                ImGui::TableHeadersRow();

                for (int i = 0; i < (int)m_reqView.reqs.size(); ++i)
                {
                    const ParsedRequirement& r = m_reqView.reqs[i];
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%d", i);
                    ImGui::TableSetColumnIndex(1); ImGui::Text("%u", r.req);
                    ImGui::TableSetColumnIndex(2); ImGui::Text("%u", r.param);
                }
                ImGui::EndTable();
            }
        }
    }
    ImGui::End();
}

// -------------------------------------------------------------
//  Extradata viewer floating window
// -------------------------------------------------------------

void MovesetEditorWindow::RenderExtradataViewWindow()
{
    if (!m_extradataView.open) return;

    ImGui::SetNextWindowSize(ImVec2(200.0f, 100.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(WinId("Cancel Extradata##edviewer").c_str(), &m_extradataView.open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    {
        if (m_extradataView.idx != 0xFFFFFFFF)
            ImGui::Text("index : %u", m_extradataView.idx);
        else
            ImGui::TextDisabled("index : (unknown)");

        ImGui::Text("value : %u", m_extradataView.value);
    }
    ImGui::End();
}

// -------------------------------------------------------------
//  Move list -- color classification (mirrors OldTool2 getMoveColor)
// -------------------------------------------------------------

enum class MoveCategory { None, Reaction, Attack, Throw, Generic };

static MoveCategory ClassifyMove(
    const ParsedMove& mv, uint32_t gid, int moveIdx,
    const std::vector<ParsedReactionList>& reacBlock)
{
    if (gid) return MoveCategory::Generic;

    // Throw: lower 12 bits of hitlevel == 0xA00
    if ((mv.hitlevel & 0xFFF) == 0xA00) return MoveCategory::Throw;

    // Attack: any hitbox slot with non-zero startup, recovery, or location
    for (int h = 0; h < 8; ++h)
    {
        if (mv.hitbox_active_start[h] || mv.hitbox_active_last[h] || mv.hitbox_location[h])
            return MoveCategory::Attack;
    }

    // Reaction: this move is referenced by any reaction list entry
    for (const auto& rl : reacBlock)
    {
        if (rl.standing          == (uint16_t)moveIdx ||
            rl.ch                == (uint16_t)moveIdx ||
            rl.crouch            == (uint16_t)moveIdx ||
            rl.crouch_ch         == (uint16_t)moveIdx ||
            rl.left_side         == (uint16_t)moveIdx ||
            rl.left_side_crouch  == (uint16_t)moveIdx ||
            rl.right_side        == (uint16_t)moveIdx ||
            rl.right_side_crouch == (uint16_t)moveIdx ||
            rl.back              == (uint16_t)moveIdx ||
            rl.back_crouch       == (uint16_t)moveIdx ||
            rl.block             == (uint16_t)moveIdx ||
            rl.crouch_block      == (uint16_t)moveIdx ||
            rl.wallslump         == (uint16_t)moveIdx ||
            rl.downed            == (uint16_t)moveIdx)
            return MoveCategory::Reaction;
    }

    return MoveCategory::None;
}

struct MoveRowColors { ImU32 bg; ImVec4 selected; };

static MoveRowColors GetMoveRowColors(MoveCategory cat)
{
    switch (cat)
    {
    case MoveCategory::Generic:
        return { IM_COL32( 30,  80, 160, 100), ImVec4(0.18f, 0.42f, 0.80f, 1.0f) };
    case MoveCategory::Throw:
        return { IM_COL32(120,  50, 160,  90), ImVec4(0.52f, 0.25f, 0.72f, 1.0f) };
    case MoveCategory::Attack:
        return { IM_COL32(160,  45,  45,  95), ImVec4(0.68f, 0.22f, 0.22f, 1.0f) };
    case MoveCategory::Reaction:
        return { IM_COL32(130, 100,  20,  90), ImVec4(0.58f, 0.46f, 0.12f, 1.0f) };
    default:
        return { 0, ImVec4(0.28f, 0.28f, 0.32f, 1.0f) };
    }
}

// Draw colored background rect for the current list item row
static void DrawMoveRowBg(MoveCategory cat)
{
    if (cat == MoveCategory::None) return;
    ImU32 col = GetMoveRowColors(cat).bg;
    ImVec2 p = ImGui::GetCursorScreenPos();
    float  w = ImGui::GetContentRegionAvail().x;
    float  h = ImGui::GetTextLineHeightWithSpacing();
    ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + w, p.y + h), col);
}

// Draw selection indicator: white outline + left accent bar
static void DrawMoveRowSelected()
{
    ImVec2 mn = ImGui::GetItemRectMin();
    ImVec2 mx = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Outer outline
    dl->AddRect(mn, mx, IM_COL32(255, 255, 255, 180), 0.0f, 0, 1.5f);
    // Left accent bar (3px wide)
    dl->AddRectFilled(mn, ImVec2(mn.x + 3.0f, mx.y), IM_COL32(255, 255, 255, 230));
}

// -------------------------------------------------------------
//  ImGui char-filter callback: blocks characters invalid in move names.
//  Blocks: space, !, ?, and Windows-filename-invalid chars: \ / : * " < > |
// -------------------------------------------------------------
static int MoveNameCharFilter(ImGuiInputTextCallbackData* data)
{
    ImWchar c = data->EventChar;
    // Block space and special chars
    static const ImWchar kBlocked[] = {
        ' ', '!', '?', '\\', '/', ':', '*', '"', '<', '>', '|', 0
    };
    for (int i = 0; kBlocked[i]; ++i)
        if (c == kBlocked[i]) return 1; // reject
    return 0;
}

// Generate a unique new move name that doesn't collide with existing displayNames.
// Pattern: baseName + "_NNNN" where NNNN increments until unique.
static std::string MakeUniqueName(const std::vector<ParsedMove>& moves, const std::string& baseName)
{
    // Check if baseName itself is free
    bool taken = false;
    for (const auto& mv : moves)
        if (mv.displayName == baseName) { taken = true; break; }
    if (!taken) return baseName;

    for (int n = 1; n < 9999; ++n)
    {
        char candidate[256];
        snprintf(candidate, sizeof(candidate), "%s_%04d", baseName.c_str(), n);
        taken = false;
        for (const auto& mv : moves)
            if (mv.displayName == candidate) { taken = true; break; }
        if (!taken) return candidate;
    }
    return baseName; // fallback (shouldn't reach here)
}

// Compute name_key and ordinal_id for a new/renamed move.
// name_key   = KamuiHash(name)
// ordinal_id = KamuiHash(UPPER(charaCode) + "_" + name)  -> moveId @ 0xF0
// Does NOT touch t_char_id (ordinal_id2).
static void ApplyKamuiHashes(ParsedMove& m, const std::string& moveName, const std::string& charaCode)
{
    m.name_key = (uint32_t)KamuiHash::Compute(moveName);

    std::string prefix = charaCode;
    for (char& c : prefix) c = (char)toupper((unsigned char)c);
    std::string ordStr = prefix + "_" + moveName;
    m.moveId = (uint32_t)KamuiHash::Compute(ordStr);
}

// -------------------------------------------------------------
//  Left panel -- move list
// -------------------------------------------------------------

void MovesetEditorWindow::RenderMoveList()
{
    // + button: add new move
    if (ImGui::Button("+##addmove")) ImGui::OpenPopup("##AddMovePopup");
    ImGui::SameLine();
    ImGui::TextDisabled("Moves (%d)", (int)m_data.moves.size());

    if (ImGui::BeginPopup("##AddMovePopup")) {
        if (ImGui::MenuItem("Create Empty Move")) {
            // Need to create an empty cancel first
            ParsedCancel emptyCancel{};
            emptyCancel.command = 0x8000;
            emptyCancel.move_id = 0x8001;
            emptyCancel.req_list_idx = 0;
            emptyCancel.extradata_idx = 0;
            emptyCancel.group_cancel_list_idx = 0xFFFFFFFF;
            emptyCancel.starting_frame = 0;
            emptyCancel.frame_window_start = 0;
            emptyCancel.frame_window_end = 0;
            emptyCancel.cancel_option = 336;
            m_data.cancelBlock.push_back(emptyCancel);

            ParsedMove empty{};
            empty.transition = 0x8001;
            empty.damage_override = -1;
            empty.anim_len_adj    = 1;

            // Prefer a known-safe anim_key from alias[1] when present.
            if (m_data.originalAliases.size() > 1 &&
                m_data.originalAliases[1] >= 0 &&
                static_cast<size_t>(m_data.originalAliases[1]) < m_data.moves.size())
            {
                empty.anim_key = m_data.moves[m_data.originalAliases[1]].anim_key;
            }
            else
            {
                empty.anim_key = 0;
            }

            // t_char_id comes from motbin header+0x160 (same value all moves share).
            empty.ordinal_id2 = m_data.tCharId;

            // Assign cancel_idx to the index of the cancel we just created
            empty.cancel_idx        = (uint32_t)m_data.cancelBlock.size() - 1;
            empty.cancel2_idx       = 0xFFFFFFFF;
            empty.hit_condition_idx = 0;           // 0 is safe; 0xFFFFFFFF crashes
            empty.voiceclip_idx     = 0xFFFFFFFF;
            empty.extra_prop_idx    = 0xFFFFFFFF;
            empty.start_prop_idx    = 0xFFFFFFFF;
            empty.end_prop_idx      = 0xFFFFFFFF;
            empty.isNew = true;
            { char base[32]; snprintf(base, sizeof(base), "NewMove_%04d", (int)m_data.moves.size());
              empty.displayName = MakeUniqueName(m_data.moves, base); }
            ApplyKamuiHashes(empty, empty.displayName, m_data.charaCode);
            m_data.moves.push_back(empty);
            m_dirty = true;
            DisableLiveEditing();
        }
        if (ImGui::MenuItem("Duplicate Current Move")) {
            if (m_selectedIdx >= 0 && m_selectedIdx < (int)m_data.moves.size()) {
                ParsedMove dup = m_data.moves[m_selectedIdx];
                dup.isNew = true;
                std::string baseName = dup.displayName + "_copy";
                dup.displayName = MakeUniqueName(m_data.moves, baseName);
                ApplyKamuiHashes(dup, dup.displayName, m_data.charaCode);
                m_data.moves.push_back(dup);
                m_dirty = true;
                DisableLiveEditing();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::Spacing();

    ImGui::SetNextItemWidth(-1.0f);
    bool searchChanged = ImGui::InputText("##search", m_searchBuf, sizeof(m_searchBuf));
    (void)searchChanged;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("Filter by name or index");
    ImGui::Separator();

    char lowerSearch[128] = {};
    size_t slen = strlen(m_searchBuf);
    for (size_t k = 0; k < slen && k < sizeof(lowerSearch) - 1; ++k)
        lowerSearch[k] = static_cast<char>(tolower(static_cast<unsigned char>(m_searchBuf[k])));
    const bool hasFilter = (lowerSearch[0] != '\0');

    // Reserve space at the bottom for the 3 live-edit buttons (2 rows)
    const float kBtnAreaH = ImGui::GetFrameHeight() * 2.0f
                          + ImGui::GetStyle().ItemSpacing.y * 3.0f;
    ImGui::BeginChild("##mew_listinner",
                      ImVec2(0.0f, ImGui::GetContentRegionAvail().y - kBtnAreaH),
                      false);

    const int total = static_cast<int>(m_data.moves.size());

    if (!hasFilter)
    {
        ImGuiListClipper clipper;
        clipper.Begin(total);
        // Force the selected item to be included so we can call SetScrollHereY on it
        if (m_moveListScrollPending && m_selectedIdx >= 0 && m_selectedIdx < total)
            clipper.IncludeItemsByIndex(m_selectedIdx, m_selectedIdx + 1);
        while (clipper.Step())
        {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
            {
                const ParsedMove& mv = m_data.moves[i];
                const uint32_t gid = (i < (int)m_data.moveToGenericId.size()) ? m_data.moveToGenericId[i] : 0u;
                char label[192];
                if (!mv.displayName.empty())
                {
                    if (gid) snprintf(label, sizeof(label), "#%04d  %s (%u)", i, mv.displayName.c_str(), gid);
                    else     snprintf(label, sizeof(label), "#%04d  %s", i, mv.displayName.c_str());
                }
                else
                {
                    if (gid) snprintf(label, sizeof(label), "#%04d (%u)", i, gid);
                    else     snprintf(label, sizeof(label), "#%04d", i);
                }

                MoveCategory cat = ClassifyMove(mv, gid, i, m_data.reactionListBlock);
                bool sel = (m_selectedIdx == i);
                DrawMoveRowBg(cat);
                ImGui::PushStyleColor(ImGuiCol_Header, GetMoveRowColors(cat).selected);
                if (cat == MoveCategory::Generic) ImGui::PushFont(g_fontBold);
                if (ImGui::Selectable(label, sel, ImGuiSelectableFlags_SpanAllColumns))
                    m_selectedIdx = i;
                if (cat == MoveCategory::Generic) ImGui::PopFont();
                ImGui::PopStyleColor();
                if (sel)
                {
                    DrawMoveRowSelected();
                    ImGui::SetItemDefaultFocus();
                    if (m_moveListScrollPending)
                    {
                        ImGui::SetScrollHereY(0.5f);
                        m_moveListScrollPending = false;
                    }
                }
            }
        }
        clipper.End();
    }
    else
    {
        for (int i = 0; i < total; ++i)
        {
            const ParsedMove& mv = m_data.moves[i];

            char idxStr[12];
            snprintf(idxStr, sizeof(idxStr), "%04d", i);

            auto containsLower = [&](const char* src) -> bool {
                char lsrc[256] = {};
                size_t n = strlen(src);
                for (size_t k = 0; k < n && k < sizeof(lsrc) - 1; ++k)
                    lsrc[k] = static_cast<char>(tolower(static_cast<unsigned char>(src[k])));
                return strstr(lsrc, lowerSearch) != nullptr;
            };

            bool match = containsLower(idxStr);
            if (!match && !mv.displayName.empty())
                match = containsLower(mv.displayName.c_str());
            if (!match) continue;

            const uint32_t gid = (i < (int)m_data.moveToGenericId.size()) ? m_data.moveToGenericId[i] : 0u;
            char label[192];
            if (!mv.displayName.empty())
            {
                if (gid) snprintf(label, sizeof(label), "#%04d  %s (%u)", i, mv.displayName.c_str(), gid);
                else     snprintf(label, sizeof(label), "#%04d  %s", i, mv.displayName.c_str());
            }
            else
            {
                if (gid) snprintf(label, sizeof(label), "#%04d (%u)", i, gid);
                else     snprintf(label, sizeof(label), "#%04d", i);
            }

            MoveCategory cat = ClassifyMove(mv, gid, i, m_data.reactionListBlock);
            bool sel = (m_selectedIdx == i);
            DrawMoveRowBg(cat);
            if (cat == MoveCategory::Generic) ImGui::PushFont(g_fontBold);
            if (ImGui::Selectable(label, sel, ImGuiSelectableFlags_SpanAllColumns))
                m_selectedIdx = i;
            if (cat == MoveCategory::Generic) ImGui::PopFont();
            if (sel)
            {
                DrawMoveRowSelected();
                ImGui::SetItemDefaultFocus();
                if (m_moveListScrollPending)
                {
                    ImGui::SetScrollHereY(0.5f);
                    m_moveListScrollPending = false;
                }
            }
        }
    }

    ImGui::EndChild();

    // Live-edit buttons -- always visible below the list
    ImGui::Spacing();
    const float halfW = (ImGui::GetContentRegionAvail().x
                         - ImGui::GetStyle().ItemSpacing.x) * 0.5f;

    // Resolve a raw game move ID: IDs >= 0x8000 are generic alias IDs that
    // must be looked up in original_aliases to get the real move index.
    auto ResolveGameMoveId = [&](int rawId) -> int
    {
        if (rawId < 0) return -1;
        if (rawId >= 0x8000)
        {
            int aliasIdx = rawId - 0x8000;
            if (aliasIdx < (int)m_data.originalAliases.size())
                return (int)m_data.originalAliases[aliasIdx];
            return -1; // alias out of range
        }
        return rawId;
    };

    if (ImGui::Button("Go to 1P move ID", ImVec2(halfW, 0.0f)))
    {
        int rawId = -1;
        if (GameLiveEdit::GetPlayerMoveId(0, rawId))
        {
            int id = ResolveGameMoveId(rawId);
            if (id >= 0 && id < (int)m_data.moves.size())
            {
                m_selectedIdx = id;
                m_moveListScrollPending = true;
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Go to 2P move ID", ImVec2(-1.0f, 0.0f)))
    {
        int rawId = -1;
        if (GameLiveEdit::GetPlayerMoveId(1, rawId))
        {
            int id = ResolveGameMoveId(rawId);
            if (id >= 0 && id < (int)m_data.moves.size())
            {
                m_selectedIdx = id;
                m_moveListScrollPending = true;
            }
        }
    }

    if (ImGui::Button("Play Move (1P)", ImVec2(-1.0f, 0.0f)))
    {
        if (m_selectedIdx >= 0 && m_selectedIdx < (int)m_data.moves.size())
            GameLiveEdit::PlayMove(m_selectedIdx);
    }
}

// -------------------------------------------------------------
//  Right panel -- move property sections
// -------------------------------------------------------------

// -- Shared property table helpers ----------------------------

static bool BeginPropTable(const char* id = "##pt", bool halfStretch = false, float labelColWidth = 220.0f)
{
    constexpr ImGuiTableFlags kFlags =
        ImGuiTableFlags_BordersInnerH |
        ImGuiTableFlags_RowBg         |
        ImGuiTableFlags_SizingFixedFit;
    if (!ImGui::BeginTable(id, 2, kFlags)) return false;
    if (halfStretch)
    {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Value",    ImGuiTableColumnFlags_WidthStretch, 1.0f);
    }
    else
    {
        ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, labelColWidth);
        ImGui::TableSetupColumn("Value",    ImGuiTableColumnFlags_WidthStretch);
    }
    return true;
}

static void RowU32(const char* lbl, uint32_t v)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1); ImGui::Text("%u", v);
}

static void RowI32(const char* lbl, int32_t v)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1); ImGui::Text("%d", v);
}

static void RowHex32(const char* lbl, uint32_t v)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1); ImGui::Text("0x%08X", v);
}

static void RowHex64(const char* lbl, uint64_t v)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1);
    ImGui::Text("0x%016llX", static_cast<unsigned long long>(v));
}

static void RowU16(const char* lbl, uint16_t v)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1); ImGui::Text("%u", v);
}

static void RowPtr(const char* lbl, uint64_t v)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1);
    if (v == 0)
        ImGui::TextDisabled("null");
    else
        ImGui::Text("0x%08llX", static_cast<unsigned long long>(v));
}

static void RowMoveRef(const char* lbl, uint16_t moveId)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1); ImGui::Text("-> #%04u", moveId);
}

static void RowStr(const char* lbl, const char* v)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1);
    if (!v || !v[0])
        ImGui::TextDisabled("(empty)");
    else
        ImGui::TextUnformatted(v);
}

static void RowIdx(const char* lbl, uint32_t idx)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1);
    if (idx == 0xFFFFFFFF) ImGui::TextDisabled("--");
    else ImGui::Text("[%u]", idx);
}

static void RowI16(const char* lbl, int16_t v)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
    ImGui::TableSetColumnIndex(1); ImGui::Text("%d", static_cast<int>(v));
}

// Clickable index-reference row.
//   valid=true  -> light green label, "[N]" value, "Click to navigate" tooltip
//   valid=false -> pink label, "[N]" or "--" value, "Navigate target not found." tooltip
static bool RowIdxLink(const char* lbl, uint32_t idx, bool valid)
{
    static constexpr ImVec4 kGreen = {0.55f, 0.85f, 0.55f, 1.0f};
    static constexpr ImVec4 kPink  = {1.00f, 0.50f, 0.65f, 1.0f};

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    if (valid)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
        bool clicked = ImGui::Selectable(lbl, false, ImGuiSelectableFlags_SpanAllColumns);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to navigate");
        ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("[%u]", idx);
        return clicked;
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kPink);
        ImGui::TextUnformatted(lbl);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Navigate target not found.");
        ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(1);
        if (idx == 0xFFFFFFFF) ImGui::TextDisabled("--");
        else                   ImGui::Text("[%u]", idx);
        return false;
    }
}

// Clickable move-reference row for transition field (shows signed int value).
//   valid=true  -> light green + clickable
//   valid=false -> pink + non-clickable + tooltip
static bool RowTransitionLink(const char* lbl, int16_t val, bool valid)
{
    static constexpr ImVec4 kGreen = {0.55f, 0.85f, 0.55f, 1.0f};
    static constexpr ImVec4 kPink  = {1.00f, 0.50f, 0.65f, 1.0f};

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    if (valid)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
        bool clicked = ImGui::Selectable(lbl, false, ImGuiSelectableFlags_SpanAllColumns);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to navigate");
        ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%d", static_cast<int>(val));
        return clicked;
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kPink);
        ImGui::TextUnformatted(lbl);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Navigate target not found.");
        ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%d", static_cast<int>(val));
        return false;
    }
}

// Clickable move-reference row -- displays as #NNNN format.
//   valid=true  -> light green, "Click to navigate" tooltip
//   valid=false -> pink, "Navigate target not found." tooltip
static bool RowMoveLink(const char* lbl, uint16_t moveId, bool valid)
{
    static constexpr ImVec4 kGreen = {0.55f, 0.85f, 0.55f, 1.0f};
    static constexpr ImVec4 kPink  = {1.00f, 0.50f, 0.65f, 1.0f};
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    if (valid)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
        bool clicked = ImGui::Selectable(lbl, false, ImGuiSelectableFlags_SpanAllColumns);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to navigate");
        ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("#%04u", moveId);
        return clicked;
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kPink);
        ImGui::TextUnformatted(lbl);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Navigate target not found.");
        ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("#%04u", moveId);
        return false;
    }
}

// Generic move ID (>=0x8000) link -- shows "0x%04X" with tooltip "(-> move #N)" when valid.
static bool RowGenericMoveLink(const char* lbl, uint16_t genericId, int resolvedIdx, bool valid)
{
    static constexpr ImVec4 kGreen = {0.55f, 0.85f, 0.55f, 1.0f};
    static constexpr ImVec4 kPink  = {1.00f, 0.50f, 0.65f, 1.0f};
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    if (valid)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
        char selId[64];
        snprintf(selId, sizeof(selId), "%s##gml", lbl);
        bool clicked = ImGui::Selectable(selId, false, ImGuiSelectableFlags_SpanAllColumns);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Click to navigate  (-> move #%d)", resolvedIdx);
        ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%u", (unsigned)genericId);
        return clicked;
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kPink);
        ImGui::TextUnformatted(lbl);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Navigate target not found.");
        ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%u", (unsigned)genericId);
        return false;
    }
}

// -------------------------------------------------------------
//  Editable row helpers -- return true if the value changed.
//  The caller is responsible for setting m_dirty.
// -------------------------------------------------------------

static bool RowU32Edit(const char* id, const char* lbl, uint32_t& v,
                       const FieldTooltip& tt = {})
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    int tmp = static_cast<int>(v);
    if (ImGui::InputInt(id, &tmp, 0, 0))
    {
        v = static_cast<uint32_t>(tmp);
        return true;
    }
    return false;
}

static bool RowI32Edit(const char* id, const char* lbl, int32_t& v,
                       const FieldTooltip& tt = {})
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    return ImGui::InputInt(id, &v, 0, 0);
}

static bool RowHex32Edit(const char* id, const char* lbl, uint32_t& v,
                         const FieldTooltip& tt = {})
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    char buf[14]; snprintf(buf, sizeof(buf), "0x%08X", v);
    ImGui::InputText(id, buf, sizeof(buf));
    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        const char* p = buf;
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
        v = static_cast<uint32_t>(strtoul(p, nullptr, 16));
        return true;
    }
    return false;
}

// Same as RowHex32Edit but omits leading zeros (e.g. 0x8000 instead of 0x00008000)
static bool RowHexCompact32Edit(const char* id, const char* lbl, uint32_t& v,
                                const FieldTooltip& tt = {})
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    char buf[14]; snprintf(buf, sizeof(buf), "0x%X", v);
    ImGui::InputText(id, buf, sizeof(buf));
    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        const char* p = buf;
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
        v = static_cast<uint32_t>(strtoul(p, nullptr, 16));
        return true;
    }
    return false;
}

static bool RowHex64Edit(const char* id, const char* lbl, uint64_t& v,
                         const FieldTooltip& tt = {})
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    char buf[22]; snprintf(buf, sizeof(buf), "0x%016llX", static_cast<unsigned long long>(v));
    ImGui::InputText(id, buf, sizeof(buf));
    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        const char* p = buf;
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
        v = static_cast<uint64_t>(strtoull(p, nullptr, 16));
        return true;
    }
    return false;
}

static bool RowU16Edit(const char* id, const char* lbl, uint16_t& v,
                       const FieldTooltip& tt = {})
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    int tmp = static_cast<int>(v);
    if (ImGui::InputInt(id, &tmp, 0, 0))
    {
        v = static_cast<uint16_t>(tmp);
        return true;
    }
    return false;
}

static bool RowI16Edit(const char* id, const char* lbl, int16_t& v,
                       const FieldTooltip& tt = {})
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    int tmp = static_cast<int>(v);
    if (ImGui::InputInt(id, &tmp, 0, 0))
    {
        v = static_cast<int16_t>(tmp);
        return true;
    }
    return false;
}

static bool RowF32Edit(const char* id, const char* lbl, float& v,
                       const FieldTooltip& tt = {})
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    return ImGui::InputFloat(id, &v, 0.0f, 0.0f, "%.6f");
}

// -------------------------------------------------------
//  Index-edit helpers: editable input + navigable label
//  Returns {changed, navigate}
// -------------------------------------------------------
struct IdxEditResult { bool changed; bool navigate; };

// Uint32 index: left col = colored clickable label (nav), right col = InputInt
static IdxEditResult RowIdxEditLink(const char* inputId, const char* lbl, uint32_t& v, bool valid)
{
    static constexpr ImVec4 kGreen = {0.55f, 0.85f, 0.55f, 1.0f};
    static constexpr ImVec4 kPink  = {1.00f, 0.50f, 0.65f, 1.0f};
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::PushStyleColor(ImGuiCol_Text, valid ? kGreen : kPink);
    char selId[96]; snprintf(selId, sizeof(selId), "%s##eilbl", lbl);
    bool nav = ImGui::Selectable(selId, false, ImGuiSelectableFlags_None);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(v == 0xFFFFFFFF ? "null" : valid ? "Click to navigate" : "Index out of range");
    ImGui::PopStyleColor();
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    int tmp = (v == 0xFFFFFFFF) ? -1 : (int)v;
    bool chg = ImGui::InputInt(inputId, &tmp, 0, 0);
    if (chg) v = (tmp < 0) ? 0xFFFFFFFF : (uint32_t)tmp;
    return {chg, nav && valid};
}

// Uint16 move id: left col = colored clickable label, right col = InputInt
// resolvedIdx >= 0 means generic id was resolved; shown in tooltip.
static IdxEditResult RowMoveEditLink(const char* inputId, const char* lbl, uint16_t& v,
                                     bool valid, int resolvedIdx = -1, bool isGeneric = false)
{
    static constexpr ImVec4 kGreen = {0.55f, 0.85f, 0.55f, 1.0f};
    static constexpr ImVec4 kPink  = {1.00f, 0.50f, 0.65f, 1.0f};
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::PushStyleColor(ImGuiCol_Text, valid ? kGreen : kPink);
    char selId[96]; snprintf(selId, sizeof(selId), "%s##meilbl", lbl);
    bool nav = ImGui::Selectable(selId, false, ImGuiSelectableFlags_None);
    if (ImGui::IsItemHovered()) {
        if (valid && isGeneric && resolvedIdx >= 0)
            ImGui::SetTooltip("Click to navigate  (-> move #%d)", resolvedIdx);
        else
            ImGui::SetTooltip(valid ? "Click to navigate" : "Navigate target not found.");
    }
    ImGui::PopStyleColor();
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    int tmp = (int)(uint32_t)v;
    bool chg = ImGui::InputInt(inputId, &tmp, 0, 0);
    if (chg) v = (uint16_t)((uint32_t)tmp & 0xFFFFu);
    return {chg, nav && valid};
}

// Finds the outer group whose absolute start index equals absIdx. Returns -1 if not found.
static int FindGroupOuter(const std::vector<std::pair<uint32_t,uint32_t>>& groups,
                          uint32_t absIdx)
{
    for (int i = 0; i < (int)groups.size(); ++i)
        if (groups[i].first == absIdx) return i;
    return -1;
}

// -------------------------------------------------------------

static void RenderSection_Hitboxes(ParsedMove& m, bool& dirty, MovesetEditorWindow* win);

void MovesetEditorWindow::RenderMoveProperties(int idx)
{
    ParsedMove& m = m_data.moves[idx];
    m_liveNoteMoveIdx = idx;

    // -- Title + summary strip --------------------------------
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.90f, 1.00f, 1.00f));
    if (!m.displayName.empty())
        ImGui::Text("Move  #%04d   %s", idx, m.displayName.c_str());
    else
        ImGui::Text("Move  #%04d", idx);
    ImGui::PopStyleColor();

    ImGui::Separator();

    // -- Tab bar ----------------------------------------------
    if (!ImGui::BeginTabBar("##move_tabs")) { m_liveNoteMoveIdx = -1; return; }

    {
        char overviewLabel[256];
        snprintf(overviewLabel, sizeof(overviewLabel),
                 "Move: %s###tab_overview", m.displayName.c_str());
        if (ImGui::BeginTabItem(overviewLabel))
        {
            ImGui::SeparatorText("General");
            ImGui::Spacing();
            RenderSection_Overview(m, m_dirty);
            ImGui::Spacing();
            ImGui::SeparatorText("Hitboxes");
            ImGui::Spacing();
            RenderSection_Hitboxes(m, m_dirty, this);
            ImGui::EndTabItem();
        }
    }

    if (ImGui::BeginTabItem("Debug###tab_debug"))
    {
        ImGui::Spacing();
        RenderSection_Unknown(m, m_dirty);
        ImGui::EndTabItem();
    }

    ImGui::EndTabBar();
    m_liveNoteMoveIdx = -1;
}

// -------------------------------------------------------------
//  Group computation helpers (placed here so navigation handlers in
//  RenderSection_Overview can call them without forward-declaration issues)
// -------------------------------------------------------------

template<typename T, typename Pred>
static std::vector<std::pair<uint32_t,uint32_t>>
ComputeGroups(const std::vector<T>& block, Pred isTerminator)
{
    std::vector<std::pair<uint32_t,uint32_t>> groups;
    if (block.empty()) return groups;
    uint32_t start = 0;
    for (uint32_t i = 0; i < (uint32_t)block.size(); ++i)
    {
        if (isTerminator(block[i]))
        {
            groups.push_back({start, i - start + 1});
            start = i + 1;
        }
    }
    if (start < (uint32_t)block.size())
        groups.push_back({start, (uint32_t)block.size() - start});
    return groups;
}

// Forward declaration -- full definition lives near RenderSubWin_Properties
static std::vector<std::pair<uint32_t,uint32_t>>
ComputeOtherPropGroups(const std::vector<ParsedExtraProp>&,
                       const std::vector<ParsedRequirement>&);

// -- Section: Overview (3-column block grid) -----------------------------------
void MovesetEditorWindow::RenderSection_Overview(ParsedMove& m, bool& dirty)
{
    using namespace MoveLabel;

    // -- Pre-compute groups (used for validity checks and click navigation) ----
    const auto cancelGroups = ComputeGroups(m_data.cancelBlock,
        +[](const ParsedCancel& c)->bool{ return c.command == 0x8000; });

    std::vector<std::pair<uint32_t,uint32_t>> hitCondGroups;
    {
        const auto& blk    = m_data.hitConditionBlock;
        const auto& reqBlk = m_data.requirementBlock;
        uint32_t start = 0;
        for (uint32_t i = 0; i < (uint32_t)blk.size(); ++i)
        {
            const auto& h = blk[i];
            bool isTerm = (h.requirement_addr == 0);
            if (!isTerm && h.req_list_idx != 0xFFFFFFFF &&
                h.req_list_idx < (uint32_t)reqBlk.size())
                isTerm = (reqBlk[h.req_list_idx].req == GameStatic::Get().data.reqListEnd);
            if (isTerm) { hitCondGroups.push_back({start, i - start + 1}); start = i + 1; }
        }
        if (start < (uint32_t)blk.size())
            hitCondGroups.push_back({start, (uint32_t)blk.size() - start});
    }

    const auto epGroups = ComputeGroups(m_data.extraPropBlock,
        +[](const ParsedExtraProp& e)->bool{ return e.type == 0 && e.id == 0; });
    const auto spGroups = ComputeOtherPropGroups(m_data.startPropBlock, m_data.requirementBlock);
    const auto npGroups = ComputeOtherPropGroups(m_data.endPropBlock,   m_data.requirementBlock);
    const auto vcGroups = ComputeGroups(m_data.voiceclipBlock,
        +[](const ParsedVoiceclip& v)->bool{ return v.val1==0xFFFFFFFFu && v.val2==0xFFFFFFFFu && v.val3==0xFFFFFFFFu; });

    // -- Validity flags -------------------------------------------------------
    const uint16_t transU16       = m.transition;
    const bool     transIsGeneric = (transU16 >= 0x8000);
    int transResolvedIdx = -1;
    if (transIsGeneric)
    {
        const uint32_t aliasIdx = transU16 - 0x8000u;
        if (aliasIdx < m_data.originalAliases.size())
        {
            const uint16_t resolved = m_data.originalAliases[aliasIdx];
            if (resolved < static_cast<uint16_t>(m_data.moves.size()))
                transResolvedIdx = static_cast<int>(resolved);
        }
    }
    else
    {
        if (transU16 < static_cast<uint16_t>(m_data.moves.size()))
            transResolvedIdx = static_cast<int>(transU16);
    }
    const bool transValid     = (transResolvedIdx >= 0);
    const bool cancelValid    = (m.cancel_idx        != 0xFFFFFFFF) && (FindGroupOuter(cancelGroups,   m.cancel_idx)        >= 0);
    const bool hitCondValid   = (m.hit_condition_idx != 0xFFFFFFFF) && (FindGroupOuter(hitCondGroups,  m.hit_condition_idx) >= 0);
    const bool voiceclipValid = (m.voiceclip_idx     != 0xFFFFFFFF) && (FindGroupOuter(vcGroups, m.voiceclip_idx) >= 0);
    const bool epValid        = (m.extra_prop_idx    != 0xFFFFFFFF) && (FindGroupOuter(epGroups,       m.extra_prop_idx)    >= 0);
    const bool spValid        = (m.start_prop_idx    != 0xFFFFFFFF) && (FindGroupOuter(spGroups,       m.start_prop_idx)    >= 0);
    const bool npValid        = (m.end_prop_idx      != 0xFFFFFFFF) && (FindGroupOuter(npGroups,       m.end_prop_idx)      >= 0);

    // -- Navigation click flags -----------------------------------------------
    bool clickCancel    = false, clickTrans     = false, clickHitCond  = false;
    bool clickVoiceclip = false, clickExtraProp = false;
    bool clickStartProp = false, clickEndProp   = false;

    // -- 2-column layout helpers ----------------------------------------------
    static constexpr ImVec4 kGreen = {0.55f, 0.85f, 0.55f, 1.0f};
    static constexpr ImVec4 kPink  = {1.00f, 0.50f, 0.65f, 1.0f};
    static constexpr ImVec4 kGray  = {0.50f, 0.50f, 0.50f, 1.0f};

    // Colored label text for navigation fields (non-clickable; navigation via Go button)
    auto NavLabel = [&](const char* lbl, bool valid, const FieldTooltip& tt = {})
    {
        ImGui::PushStyleColor(ImGuiCol_Text, valid ? kGreen : kPink);
        ImGui::TextUnformatted(lbl);
        ImGui::PopStyleColor();
        ShowFieldTooltip(tt);
    };

    // "Go →" button drawn with ImDrawList (font-independent arrow triangle).
    const float kArrowW = ImGui::GetFrameHeight() * 0.38f;
    const float kBtnW   = ImGui::CalcTextSize("Go ").x + kArrowW
                        + ImGui::GetStyle().FramePadding.x * 2.0f + 4.0f;

    // "Go →" button: always rendered; disabled (greyed) when !valid.
    // Returns true only when clicked and valid.
    auto GoButton = [&](const char* id, bool valid) -> bool
    {
        if (!valid) ImGui::BeginDisabled();

        const float  h  = ImGui::GetFrameHeight();
        bool clicked    = ImGui::InvisibleButton(id, ImVec2(kBtnW, h));
        const ImVec2 p0 = ImGui::GetItemRectMin();
        const ImVec2 p1 = ImGui::GetItemRectMax();
        const bool   hov= ImGui::IsItemHovered();
        const bool   act= ImGui::IsItemActive();

        // Button background (GetColorU32 respects BeginDisabled alpha automatically)
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1,
            ImGui::GetColorU32(act ? ImGuiCol_ButtonActive
                                   : hov ? ImGuiCol_ButtonHovered
                                         : ImGuiCol_Button),
            ImGui::GetStyle().FrameRounding);
        dl->AddRect(p0, p1,
            ImGui::GetColorU32(ImGuiCol_Border),
            ImGui::GetStyle().FrameRounding);

        // "Go " text + right-pointing triangle, centred in button
        const ImU32  col    = ImGui::GetColorU32(ImGuiCol_Text);
        const char*  txt    = "Go ";
        const ImVec2 txtSz  = ImGui::CalcTextSize(txt);
        const float  totalW = txtSz.x + kArrowW;
        const float  startX = p0.x + (kBtnW - totalW) * 0.5f;
        const float  midY   = (p0.y + p1.y) * 0.5f;
        const float  arrowH = h * 0.30f;

        dl->AddText(ImVec2(startX, midY - txtSz.y * 0.5f), col, txt);
        dl->AddTriangleFilled(
            ImVec2(startX + txtSz.x,          midY - arrowH * 0.5f),
            ImVec2(startX + txtSz.x,          midY + arrowH * 0.5f),
            ImVec2(startX + txtSz.x + kArrowW, midY),
            col);

        if (!valid) ImGui::EndDisabled();
        return clicked && valid;
    };

    // -- 2-column layout: left col (fields 1-15), right col (fields 16-28) -----
    // Outer table splits the area into two equal halves.
    // Each half uses an inner table with label(50%) | input(50%).
    constexpr ImGuiTableFlags kOuterF = ImGuiTableFlags_PadOuterX;
    constexpr ImGuiTableFlags kInnerF = ImGuiTableFlags_BordersInnerH
                                      | ImGuiTableFlags_RowBg
                                      | ImGuiTableFlags_SizingStretchSame;

    if (!ImGui::BeginTable("##gen_outer", 2, kOuterF)) return;
    ImGui::TableSetupColumn("left",  ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("right", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableNextRow();

    // Helper: begin a row in the current inner table, put label in col0, set col1 active.
    // Returns with the cursor in the input column (1).
    auto FieldRow = [](const char* lbl, const FieldTooltip& tt = {})
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("%s", lbl);
        ShowFieldTooltip(tt);
        ImGui::TableSetColumnIndex(1);
    };

    // =====================================================================
    // LEFT COLUMN — fields 1-15
    // =====================================================================
    ImGui::TableNextColumn();
    if (ImGui::BeginTable("##gen_left", 2, kInnerF))
    {
        ImGui::TableSetupColumn("lbl", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("inp", ImGuiTableColumnFlags_WidthStretch, 1.0f);

        // 1. name
        FieldRow(Name, FieldTT::Move::Name);
        {
            char nameBuf[256]; snprintf(nameBuf, sizeof(nameBuf), "%s", m.displayName.c_str());
            ImGui::SetNextItemWidth(-1.0f);

            // Check for duplicate name among other moves (warn-only)
            bool isDupeName = false;
            for (int di = 0; di < (int)m_data.moves.size(); ++di) {
                if (di != m_selectedIdx && m_data.moves[di].displayName == m.displayName) {
                    isDupeName = true; break;
                }
            }
            if (isDupeName)
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.3f, 0.3f, 1.0f));

            // For new moves: filter out invalid chars; for original moves: allow free editing
            ImGuiInputTextFlags nameFlags = ImGuiInputTextFlags_None;
            if (m.isNew)
                nameFlags |= ImGuiInputTextFlags_CallbackCharFilter;

            ImGui::InputText("##move_name", nameBuf, sizeof(nameBuf), nameFlags,
                             m.isNew ? MoveNameCharFilter : nullptr);

            if (isDupeName) {
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                    ImGui::SetTooltip("Duplicate name — another move already uses this name.");
            }

            if (ImGui::IsItemDeactivatedAfterEdit())
            {
                m.displayName = nameBuf;
                // For new moves: recompute name_key and ordinal_id from the new name
                if (m.isNew && nameBuf[0] != '\0')
                    ApplyKamuiHashes(m, m.displayName, m_data.charaCode);
                if (nameBuf[0] != '\0') m_customNames[m_selectedIdx] = m.displayName;
                else                    m_customNames.erase(m_selectedIdx);
                SaveEditorDatas();
                dirty = true; NoteLiveMoveEdit();
            }
        }

        // 2. name_key
        FieldRow(NameKey, FieldTT::Move::NameKey);
        { char buf[14]; snprintf(buf, sizeof(buf), "0x%08X", m.name_key);
          ImGui::SetNextItemWidth(-1.0f);
          ImGui::InputText("##namekey_ro", buf, sizeof(buf), ImGuiInputTextFlags_ReadOnly); }

        // 3. anim_key
        {
            const bool db = m_animNameDB.IsLoaded();
            const char* kamuiAnimName = LabelDB::Get().GetMoveName(m.anim_key);
            if (m_animKeyBufIdx != m_selectedIdx)
            {
                m_animKeyBufIdx = m_selectedIdx;
                if (kamuiAnimName)
                    snprintf(m_animKeyBuf, sizeof(m_animKeyBuf), "%s", kamuiAnimName);
                else if (db)
                {
                    std::string animName = m_animNameDB.AnimKeyToName(m.anim_key);
                    if (!animName.empty())
                        snprintf(m_animKeyBuf, sizeof(m_animKeyBuf), "%s", animName.c_str());
                    else
                        snprintf(m_animKeyBuf, sizeof(m_animKeyBuf), "0x%08X", m.anim_key);
                }
                else
                    snprintf(m_animKeyBuf, sizeof(m_animKeyBuf), "0x%08X", m.anim_key);
            }
            uint32_t resolvedKey = 0;
            const bool animValid = db && m_animNameDB.NameToAnimKey(m_animKeyBuf, resolvedKey);
            const bool hasKamui  = (kamuiAnimName != nullptr);
            // kamui 이름이 있는 경우 버퍼가 정확히 그 이름과 일치해야만 유효
            const bool bufMatchesKamui = hasKamui && (strcmp(m_animKeyBuf, kamuiAnimName) == 0);
            const bool effectiveValid  = hasKamui ? bufMatchesKamui : animValid;
            const bool isComRef  = !hasKamui && db && !animValid
                                 && m_animKeyBuf[0] == '0'
                                 && (m_animKeyBuf[1] == 'x' || m_animKeyBuf[1] == 'X');
            static constexpr ImVec4 kYellow = {1.00f, 0.85f, 0.30f, 1.0f};
            const ImVec4& lblCol = effectiveValid ? kGreen : (!db ? kGray : (isComRef ? kYellow : kPink));

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushStyleColor(ImGuiCol_Text, lblCol);
            ImGui::TextUnformatted(AnimKey);
            ImGui::PopStyleColor();
            ShowFieldTooltip(FieldTT::Move::AnimKey);
            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-(kBtnW + ImGui::GetStyle().ItemSpacing.x));
            if (db)
            {
                const uint32_t prevAnimKey = m.anim_key;
                if (ImGui::InputText("##animkeyinput", m_animKeyBuf, sizeof(m_animKeyBuf)))
                {
                    uint32_t newKey = 0;
                    if (m_animNameDB.NameToAnimKey(m_animKeyBuf, newKey)) {
                        // Reject if the resolved key belongs to a kamui-recovered animation
                        // but the buffer doesn't match its kamui name — must use kamui name
                        const char* resolvedKamui = LabelDB::Get().GetMoveName(newKey);
                        if (!resolvedKamui || strcmp(m_animKeyBuf, resolvedKamui) == 0) {
                            m.anim_key = newKey; dirty = true; NoteLiveMoveEdit();
                        }
                    } else {
                        // Try KamuiHash reverse lookup (kamui dict name typed directly)
                        uint32_t kh = (uint32_t)KamuiHash::Compute(m_animKeyBuf);
                        if (LabelDB::Get().GetMoveName(kh) != nullptr) {
                            m.anim_key = kh; dirty = true; NoteLiveMoveEdit();
                        } else if (m_animKeyBuf[0]=='0' && (m_animKeyBuf[1]=='x'||m_animKeyBuf[1]=='X')) {
                            char* end;
                            uint32_t v = (uint32_t)strtoul(m_animKeyBuf + 2, &end, 16);
                            if (end != m_animKeyBuf + 2) { m.anim_key = v; dirty = true; NoteLiveMoveEdit(); }
                        }
                    }
                }
                if (m.anim_key != prevAnimKey && m_animMgr) {
                    int32_t tf = m_animMgr->GetTotalFramesForKey(m.anim_key);
                    if (tf >= 0) m.anim_len = tf + 1;
                }
            }
            else
            {
                char roBuf[32]; snprintf(roBuf, sizeof(roBuf), "0x%08X", m.anim_key);
                ImGui::InputText("##animkey_ro", roBuf, sizeof(roBuf), ImGuiInputTextFlags_ReadOnly);
            }
            ImGui::SameLine();
            if (GoButton("Go \xe2\x86\x92##animkey_go", effectiveValid))
            {
                m_animMgrVisible = true;
                if (m_animMgr) {
                    m_animMgr->Show();
                    if (m_selectedIdx >= 0 && m_selectedIdx < (int)m_data.moves.size())
                        m_animMgr->NavigateByMotbinKey(0, m_data.moves[m_selectedIdx].anim_key);
                }
            }
        }

        // 4. skeleton_id (runtime handle high dword)
        FieldRow(SkeletonId, FieldTT::Move::SkeletonId);
        { char buf[14]; snprintf(buf, sizeof(buf), "0x%08X", m.anim_handle_hi ? m.anim_handle_hi : m.anmbin_body_sub_idx);
          ImGui::SetNextItemWidth(-1.0f);
          ImGui::InputText("##skelid_ro", buf, sizeof(buf), ImGuiInputTextFlags_ReadOnly); }

        // 5. vuln
        FieldRow(Vuln, FieldTT::Move::Vuln);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m.vuln;
          if (ImGui::InputInt("##vuln", &tmp, 0, 0)) { m.vuln = (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        // 6. hitlevel
        FieldRow(Hitlevel, FieldTT::Move::Hitlevel);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m.hitlevel;
          if (ImGui::InputInt("##hitlevel", &tmp, 0, 0)) { m.hitlevel = (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        // 7. cancel_idx
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); NavLabel(CancelIdx, cancelValid, FieldTT::Move::CancelIdx);
        ImGui::TableSetColumnIndex(1);
        { ImGui::SetNextItemWidth(-(kBtnW + ImGui::GetStyle().ItemSpacing.x));
          int tmp = (m.cancel_idx == 0xFFFFFFFF) ? -1 : (int)m.cancel_idx;
          if (ImGui::InputInt("##cancel_idx", &tmp, 0, 0)) { m.cancel_idx = (tmp < 0) ? 0xFFFFFFFF : (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); }
          ImGui::SameLine(); if (GoButton("Go \xe2\x86\x92##cancel_go", cancelValid)) clickCancel = true; }

        // 8. transition
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); NavLabel(Transition, transValid, FieldTT::Move::Transition);
        ImGui::TableSetColumnIndex(1);
        { ImGui::SetNextItemWidth(-(kBtnW + ImGui::GetStyle().ItemSpacing.x));
          int tmp = (int)(uint32_t)m.transition;
          if (ImGui::InputInt("##transition", &tmp, 0, 0)) { m.transition = (uint16_t)((uint32_t)tmp & 0xFFFFu); dirty = true; NoteLiveMoveEdit(); }
          ImGui::SameLine(); if (GoButton("Go \xe2\x86\x92##trans_go", transValid)) clickTrans = true; }

        // 9. anim_len (auto-updated from PANM header when anim_key changes; game recalculates at runtime)
        FieldRow(AnimLen, FieldTT::Move::AnimLen);
        { char alBuf[16]; snprintf(alBuf, sizeof(alBuf), "%d", m.anim_len);
          ImGui::SetNextItemWidth(-1.0f);
          ImGui::InputText("##anim_len", alBuf, sizeof(alBuf), ImGuiInputTextFlags_ReadOnly); }

        // 10. hit_condition_idx
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); NavLabel(HitCondIdx, hitCondValid, FieldTT::Move::HitCondIdx);
        ImGui::TableSetColumnIndex(1);
        { ImGui::SetNextItemWidth(-(kBtnW + ImGui::GetStyle().ItemSpacing.x));
          int tmp = (m.hit_condition_idx == 0xFFFFFFFF) ? -1 : (int)m.hit_condition_idx;
          if (ImGui::InputInt("##hitcond_idx", &tmp, 0, 0)) { m.hit_condition_idx = (tmp < 0) ? 0xFFFFFFFF : (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); }
          ImGui::SameLine(); if (GoButton("Go \xe2\x86\x92##hc_go", hitCondValid)) clickHitCond = true; }

        // 11. voiceclip_idx
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); NavLabel(VoiceclipIdx, voiceclipValid, FieldTT::Move::VoiceclipIdx);
        ImGui::TableSetColumnIndex(1);
        { ImGui::SetNextItemWidth(-(kBtnW + ImGui::GetStyle().ItemSpacing.x));
          int tmp = (m.voiceclip_idx == 0xFFFFFFFF) ? -1 : (int)m.voiceclip_idx;
          if (ImGui::InputInt("##voice_idx", &tmp, 0, 0)) { m.voiceclip_idx = (tmp < 0) ? 0xFFFFFFFF : (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); }
          ImGui::SameLine(); if (GoButton("Go \xe2\x86\x92##vc_go", voiceclipValid)) clickVoiceclip = true; }

        // 12. extra_prop_idx
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); NavLabel(ExtraPropIdx, epValid, FieldTT::Move::ExtraPropIdx);
        ImGui::TableSetColumnIndex(1);
        { ImGui::SetNextItemWidth(-(kBtnW + ImGui::GetStyle().ItemSpacing.x));
          int tmp = (m.extra_prop_idx == 0xFFFFFFFF) ? -1 : (int)m.extra_prop_idx;
          if (ImGui::InputInt("##eprop_idx", &tmp, 0, 0)) { m.extra_prop_idx = (tmp < 0) ? 0xFFFFFFFF : (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); }
          ImGui::SameLine(); if (GoButton("Go \xe2\x86\x92##ep_go", epValid)) clickExtraProp = true; }

        // 13. start_prop_idx
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); NavLabel(StartPropIdx, spValid, FieldTT::Move::StartPropIdx);
        ImGui::TableSetColumnIndex(1);
        { ImGui::SetNextItemWidth(-(kBtnW + ImGui::GetStyle().ItemSpacing.x));
          int tmp = (m.start_prop_idx == 0xFFFFFFFF) ? -1 : (int)m.start_prop_idx;
          if (ImGui::InputInt("##sprop_idx", &tmp, 0, 0)) { m.start_prop_idx = (tmp < 0) ? 0xFFFFFFFF : (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); }
          ImGui::SameLine(); if (GoButton("Go \xe2\x86\x92##sp_go", spValid)) clickStartProp = true; }

        // 14. end_prop_idx
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); NavLabel(EndPropIdx, npValid, FieldTT::Move::EndPropIdx);
        ImGui::TableSetColumnIndex(1);
        { ImGui::SetNextItemWidth(-(kBtnW + ImGui::GetStyle().ItemSpacing.x));
          int tmp = (m.end_prop_idx == 0xFFFFFFFF) ? -1 : (int)m.end_prop_idx;
          if (ImGui::InputInt("##nprop_idx", &tmp, 0, 0)) { m.end_prop_idx = (tmp < 0) ? 0xFFFFFFFF : (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); }
          ImGui::SameLine(); if (GoButton("Go \xe2\x86\x92##np_go", npValid)) clickEndProp = true; }

        // 15. _0xCE
        FieldRow(CE, FieldTT::Move::CE);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m._0xCE;
          if (ImGui::InputInt("##0xCE", &tmp, 0, 0)) { m._0xCE = (int16_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        ImGui::EndTable();
    } // end left column inner table

    // =====================================================================
    // RIGHT COLUMN — fields 16-28
    // =====================================================================
    ImGui::TableNextColumn();
    if (ImGui::BeginTable("##gen_right", 2, kInnerF))
    {
        ImGui::TableSetupColumn("lbl", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("inp", ImGuiTableColumnFlags_WidthStretch, 1.0f);

        // 16. t_char_id
        FieldRow(TCharId, FieldTT::Move::TCharId);
        { char buf[14]; snprintf(buf, sizeof(buf), "0x%08X", m.ordinal_id2);
          ImGui::SetNextItemWidth(-1.0f);
          ImGui::InputText("##t_char_id", buf, sizeof(buf), ImGuiInputTextFlags_ReadOnly); }

        // 17. ordinal_id
        FieldRow(OrdinalId, FieldTT::Move::OrdinalId);
        { char buf[14]; snprintf(buf, sizeof(buf), "0x%08X", m.moveId);
          ImGui::SetNextItemWidth(-1.0f);
          ImGui::InputText("##ordinal_id", buf, sizeof(buf));
          if (ImGui::IsItemDeactivatedAfterEdit())
          {
              const char* p = buf; if (p[0]=='0' && (p[1]=='x'||p[1]=='X')) p += 2;
              m.moveId = (uint32_t)strtoul(p, nullptr, 16); dirty = true; NoteLiveMoveEdit();
          } }

        // 18. damage_override
        FieldRow(DamageOverride, FieldTT::Move::DamageOverride);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m.damage_override;
          if (ImGui::InputInt("##damage_override", &tmp, 0, 0)) {
              m.damage_override = (int16_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        // 19. anim_len_adj
        FieldRow(AnimLenAdj, FieldTT::Move::AnimLenAdj);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m.anim_len_adj;
          if (ImGui::InputInt("##anim_len_adj", &tmp, 0, 0)) {
              m.anim_len_adj = tmp; dirty = true; NoteLiveMoveEdit(); } }

        // 20. airborne_start
        FieldRow(AirborneStart, FieldTT::Move::AirborneStart);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m.airborne_start;
          if (ImGui::InputInt("##airborne_start", &tmp, 0, 0)) { m.airborne_start = (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        // 21. airborne_end
        FieldRow(AirborneEnd, FieldTT::Move::AirborneEnd);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m.airborne_end;
          if (ImGui::InputInt("##airborne_end", &tmp, 0, 0)) { m.airborne_end = (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        // 22. ground_fall
        FieldRow(GroundFall, FieldTT::Move::GroundFall);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m.ground_fall;
          if (ImGui::InputInt("##ground_fall", &tmp, 0, 0)) { m.ground_fall = (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        // 23. _0x154
        FieldRow(F0x154, FieldTT::Move::F0x154);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m._0x154;
          if (ImGui::InputInt("##0x154", &tmp, 0, 0)) { m._0x154 = (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        // 24. u6
        FieldRow(U6, FieldTT::Move::U6);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m.u6;
          if (ImGui::InputInt("##u6", &tmp, 0, 0)) { m.u6 = (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        // 25. u15
        FieldRow(U15, FieldTT::Move::U15);
        { char buf[14]; snprintf(buf, sizeof(buf), "0x%08X", m.u15);
          ImGui::SetNextItemWidth(-1.0f);
          ImGui::InputText("##u15", buf, sizeof(buf));
          if (ImGui::IsItemDeactivatedAfterEdit())
          {
              const char* p = buf; if (p[0]=='0' && (p[1]=='x'||p[1]=='X')) p += 2;
              m.u15 = (uint32_t)strtoul(p, nullptr, 16); dirty = true; NoteLiveMoveEdit();
          } }

        // 26. collision
        FieldRow(Collision, FieldTT::Move::Collision);
        { ImGui::SetNextItemWidth(-1.0f);
          int16_t col16 = static_cast<int16_t>(m.collision);
          int tmp = (int)col16;
          if (ImGui::InputInt("##collision", &tmp, 0, 0)) { m.collision = static_cast<uint16_t>((int16_t)tmp); dirty = true; NoteLiveMoveEdit(); } }

        // 27. distance
        FieldRow(Distance, FieldTT::Move::Distance);
        { ImGui::SetNextItemWidth(-1.0f);
          int16_t dist16 = static_cast<int16_t>(m.distance);
          int tmp = (int)dist16;
          if (ImGui::InputInt("##distance", &tmp, 0, 0)) { m.distance = static_cast<uint16_t>((int16_t)tmp); dirty = true; NoteLiveMoveEdit(); } }

        // 28. u18
        FieldRow(U18, FieldTT::Move::U18);
        { ImGui::SetNextItemWidth(-1.0f);
          int tmp = (int)m.u18;
          if (ImGui::InputInt("##u18", &tmp, 0, 0)) { m.u18 = (uint32_t)tmp; dirty = true; NoteLiveMoveEdit(); } }

        ImGui::EndTable();
    } // end right column inner table

    ImGui::EndTable();


    // -- Index navigation handlers (reuse pre-computed groups) ----------------
    if (clickCancel)
    {
        int gi = FindGroupOuter(cancelGroups, m.cancel_idx);
        if (gi >= 0)
        {
            m_cancelsWin.cancelSel.outer       = gi;
            m_cancelsWin.cancelSel.inner       = 0;
            m_cancelsWin.cancelSel.scrollOuter = true;
        }
        m_cancelsWin.open         = true;
        m_cancelsWin.pendingFocus = true;
    }
    if (clickTrans)
    {
        m_selectedIdx           = transResolvedIdx;
        m_moveListScrollPending = true;
    }
    if (clickHitCond)
    {
        int gi = FindGroupOuter(hitCondGroups, m.hit_condition_idx);
        if (gi >= 0)
        {
            m_hitCondWinSel.outer       = gi;
            m_hitCondWinSel.inner       = 0;
            m_hitCondWinSel.scrollOuter = true;
        }
        m_hitCondWinOpen  = true;
        m_hitCondWinFocus = true;
    }
    if (clickVoiceclip)
    {
        int gi = FindGroupOuter(vcGroups, m.voiceclip_idx);
        if (gi >= 0)
        {
            m_voiceclipSel.outer       = gi;
            m_voiceclipSel.inner       = 0;
            m_voiceclipSel.scrollOuter = true;
        }
        m_voiceclipWinOpen   = true;
        m_voiceclipWinFocus  = true;
    }
    if (clickExtraProp)
    {
        int gi = FindGroupOuter(epGroups, m.extra_prop_idx);
        if (gi >= 0)
        {
            m_propertiesWin.epSel.outer       = gi;
            m_propertiesWin.epSel.inner       = 0;
            m_propertiesWin.epSel.scrollOuter = true;
        }
        m_propertiesWin.open         = true;
        m_propertiesWin.pendingFocus = true;
        m_propertiesWin.pendingTab   = 0;
    }
    if (clickStartProp)
    {
        int gi = FindGroupOuter(spGroups, m.start_prop_idx);
        if (gi >= 0)
        {
            m_propertiesWin.spSel.outer       = gi;
            m_propertiesWin.spSel.inner       = 0;
            m_propertiesWin.spSel.scrollOuter = true;
        }
        m_propertiesWin.open         = true;
        m_propertiesWin.pendingFocus = true;
        m_propertiesWin.pendingTab   = 1;
    }
    if (clickEndProp)
    {
        int gi = FindGroupOuter(npGroups, m.end_prop_idx);
        if (gi >= 0)
        {
            m_propertiesWin.npSel.outer       = gi;
            m_propertiesWin.npSel.inner       = 0;
            m_propertiesWin.npSel.scrollOuter = true;
        }
        m_propertiesWin.open         = true;
        m_propertiesWin.pendingFocus = true;
        m_propertiesWin.pendingTab   = 2;
    }
}

// -- Section: Debug (raw encrypted blocks) --------------------

void MovesetEditorWindow::RenderSection_Unknown(ParsedMove& m, bool& dirty)
{
    ImGui::TextDisabled("Raw 64-bit encrypted values as stored in file.");
    ImGui::Spacing();

    if (!BeginPropTable("##unk")) return;

    // Read-only row helpers — visually identical to editable InputText but non-editable
    auto RowHex64RO = [](const char* id, const char* lbl, uint64_t v) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-1.0f);
        char buf[22]; snprintf(buf, sizeof(buf), "0x%016llX", static_cast<unsigned long long>(v));
        ImGui::InputText(id, buf, sizeof(buf), ImGuiInputTextFlags_ReadOnly);
    };
    auto RowU32RO = [](const char* id, const char* lbl, uint32_t v) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl);
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-1.0f);
        char buf[16]; snprintf(buf, sizeof(buf), "%u", v);
        ImGui::InputText(id, buf, sizeof(buf), ImGuiInputTextFlags_ReadOnly);
    };

    if (RowHex64Edit("##u1", MoveLabel::U1, m.u1)) { dirty = true; NoteLiveMoveEdit(); }
    if (RowHex64Edit("##u2", MoveLabel::U2, m.u2)) { dirty = true; NoteLiveMoveEdit(); }
    if (RowHex64Edit("##u3", MoveLabel::U3, m.u3)) { dirty = true; NoteLiveMoveEdit(); }
    if (RowHex64Edit("##u4", MoveLabel::U4, m.u4)) { dirty = true; NoteLiveMoveEdit(); }
    RowHex64RO("##enc_namekey_ro",  MoveLabel::EncNameKey,     m.encrypted_name_key);
    RowHex64RO("##name_enckey_ro",  MoveLabel::NameEncKey,     m.name_encryption_key);
    RowHex64RO("##enc_animkey_ro",  MoveLabel::EncAnimKey,     m.encrypted_anim_key);
    RowHex64RO("##anim_enckey_ro",  MoveLabel::AnimEncKey,     m.anim_encryption_key);
    RowU32RO  ("##anmbin_idx_ro",   MoveLabel::AnmbinBodyIdx,  m.anmbin_body_idx);
    RowHex64RO("##enc_vuln_ro",     MoveLabel::EncVuln,        m.encrypted_vuln);
    RowHex64RO("##vuln_enckey_ro",  MoveLabel::VulnEncKey,     m.vuln_encryption_key);
    RowHex64RO("##enc_hitlev_ro",   MoveLabel::EncHitlevel,    m.encrypted_hitlevel);
    RowHex64RO("##hitlev_enckey_ro",MoveLabel::HitlevelEncKey, m.hitlevel_encryption_key);
    RowHex64RO("##enc_ordid2_ro",   MoveLabel::EncOrdinalId2,  m.encrypted_ordinal_id2);
    RowHex64RO("##ordid2_key_ro",   MoveLabel::OrdinalId2Key,  m.ordinal_id2_enc_key);
    RowHex64RO("##enc_ordid_ro",    MoveLabel::EncOrdinalId,   m.encrypted_ordinal_id);
    RowHex64RO("##ordid_enckey_ro", MoveLabel::OrdinalEncKey,  m.ordinal_encryption_key);
    ImGui::EndTable();
}

// -------------------------------------------------------------
//  Hitbox tab
// -------------------------------------------------------------

static void RenderSection_Hitboxes(ParsedMove& m, bool& dirty, MovesetEditorWindow* win)
{
    // active_frame: move-level startup/recovery (0x158/0x15C).
    // OldTool2 calls these first_active_frame / last_active_frame.
    // The game reads 0x158 for hitbox timing; always equals hitbox1 active_start
    // in original movesets.
    if (BeginPropTable("##hb_active_frame", true))
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("%s", MoveLabel::ActiveFrame);
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f - 4.0f);
        { int tmp = (int)m.startup;
          if (ImGui::InputInt("##af_start", &tmp, 0, 0)) { m.startup = (uint32_t)tmp; dirty = true; if (win) win->NoteLiveMoveEdit(); } }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        { int tmp = (int)m.recovery;
          if (ImGui::InputInt("##af_last",  &tmp, 0, 0)) { m.recovery = (uint32_t)tmp; dirty = true; if (win) win->NoteLiveMoveEdit(); } }
        ImGui::EndTable();
    }
    ImGui::Spacing();

    static const char* const kFloatLabels[8] = {
        HitboxLabel::Thickness, HitboxLabel::VertHeight,
        HitboxLabel::LoFwd, HitboxLabel::LoUp, HitboxLabel::LoSide,
        HitboxLabel::HiFwd, HitboxLabel::HiUp, HitboxLabel::HiSide,
    };
    static const FieldTooltip* const kFloatTips[8] = {
        &FieldTT::Hitbox::Thickness, &FieldTT::Hitbox::VertHeight,
        &FieldTT::Hitbox::LoFwd, &FieldTT::Hitbox::LoUp, &FieldTT::Hitbox::LoSide,
        &FieldTT::Hitbox::HiFwd, &FieldTT::Hitbox::HiUp, &FieldTT::Hitbox::HiSide,
    };

    for (int h = 0; h < 8; ++h)
    {
        const uint32_t start = m.hitbox_active_start[h];
        const uint32_t last  = m.hitbox_active_last[h];
        const uint32_t loc   = m.hitbox_location[h];
        const float*   fl    = m.hitbox_floats[h];
        const int32_t  flag  = m.hitbox_flag[h];

        // Collapsed header label: one line summary
        char header[288];
        snprintf(header, sizeof(header),
            "Hitbox %d   ACTIVE: %u -> %u   LOC: 0x%08X   "
            "FLOATS: %.3f, %.3f, %.3f, %.3f, %.3f, %.3f, %.3f, %.3f   FLAG: 0x%X###hb%d",
            h + 1, start, last, loc,
            fl[0], fl[1], fl[2], fl[3], fl[4], fl[5], fl[6], fl[7],
            (unsigned)flag, h);

        if (ImGui::CollapsingHeader(header))
        {
            ImGui::Indent(16.0f);

            if (BeginPropTable("##hbdt", true))
            {
                char id[32];
                snprintf(id, sizeof(id), "##hb%d_start", h);
                if (RowU32Edit(id, HitboxLabel::ActiveStart, m.hitbox_active_start[h], FieldTT::Hitbox::ActiveStart)) { dirty = true; if (win) win->NoteLiveMoveEdit(); }
                snprintf(id, sizeof(id), "##hb%d_last", h);
                if (RowU32Edit(id, HitboxLabel::ActiveLast,  m.hitbox_active_last[h],  FieldTT::Hitbox::ActiveLast))  { dirty = true; if (win) win->NoteLiveMoveEdit(); }
                snprintf(id, sizeof(id), "##hb%d_loc", h);
                if (RowHex32Edit(id, HitboxLabel::Location,  m.hitbox_location[h],     FieldTT::Hitbox::Location))    { dirty = true; if (win) win->NoteLiveMoveEdit(); }
                for (int f = 0; f < 8; ++f)
                {
                    snprintf(id, sizeof(id), "##hb%d_f%d", h, f);
                    if (RowF32Edit(id, kFloatLabels[f], m.hitbox_floats[h][f], *kFloatTips[f])) { dirty = true; if (win) win->NoteLiveMoveEdit(); }
                }
                snprintf(id, sizeof(id), "##hb%d_flag", h);
                { uint32_t flagBits = static_cast<uint32_t>(m.hitbox_flag[h]);
                  if (RowHex32Edit(id, HitboxLabel::HitLineFlag, flagBits, FieldTT::Hitbox::HitLineFlag)) {
                      m.hitbox_flag[h] = static_cast<int32_t>(flagBits);
                      dirty = true; if (win) win->NoteLiveMoveEdit(); } }
                ImGui::EndTable();
            }

            ImGui::Unindent(16.0f);
            ImGui::Spacing();
        }
    }
}

// -------------------------------------------------------------
//  2-level list helper: renders outer list in current child window.
//  Returns true if the selected inner item changed.
// -------------------------------------------------------------

static void Render2LevelOuterList(
    const std::vector<std::pair<uint32_t,uint32_t>>& groups,
    MovesetEditorWindow::TwoLevelSel& sel,
    const char* listLabel)
{
    ImGui::TextDisabled("%s (%d)", listLabel, (int)groups.size());
    ImGui::Separator();
    for (int gi = 0; gi < (int)groups.size(); ++gi)
    {
        uint32_t count = groups[gi].second;
        uint32_t items = count;
        char lbl[48];
        snprintf(lbl, sizeof(lbl), "#%u  %u items##g%d", groups[gi].first, items, gi);
        bool sel_ = (sel.outer == gi);
        if (ImGui::Selectable(lbl, sel_))
        {
            sel.outer = gi;
            sel.inner = 0;
        }
        if (sel_ && sel.scrollOuter)
        {
            ImGui::SetScrollHereY(0.5f);
            sel.scrollOuter = false;
        }
    }
}

// -------------------------------------------------------------
//  View menu
// -------------------------------------------------------------

void MovesetEditorWindow::RenderMenuBar()
{
    if (!ImGui::BeginMenuBar()) return;

    if (ImGui::BeginMenu("File"))
    {
        if (ImGui::MenuItem("Save", "Ctrl+S", false, m_dirty))
            SaveToFile();
        ImGui::MenuItem("Save As...", nullptr, false, false); // not yet implemented
        ImGui::Separator();
        if (ImGui::MenuItem("Close Editor"))
            RequestClose();
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Edit"))
    {
        // reserved for future features
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("View"))
    {
        if (ImGui::BeginMenu("Layout"))
        {
            if (ImGui::MenuItem("Requirements",   nullptr, m_reqWinOpen))        m_reqWinOpen        = !m_reqWinOpen;
            if (ImGui::MenuItem("Cancels",         nullptr, m_cancelsWin.open))   m_cancelsWin.open   = !m_cancelsWin.open;
            if (ImGui::MenuItem("Hit Conditions",  nullptr, m_hitCondWinOpen))    m_hitCondWinOpen    = !m_hitCondWinOpen;
            if (ImGui::MenuItem("Reaction Lists",  nullptr, m_reacWin.open))      m_reacWin.open      = !m_reacWin.open;
            if (ImGui::MenuItem("Pushbacks",       nullptr, m_pushbackWin.open))  m_pushbackWin.open  = !m_pushbackWin.open;
            if (ImGui::MenuItem("Voiceclips",      nullptr, m_voiceclipWinOpen))  m_voiceclipWinOpen  = !m_voiceclipWinOpen;
            if (ImGui::MenuItem("Properties",      nullptr, m_propertiesWin.open))m_propertiesWin.open= !m_propertiesWin.open;
            if (ImGui::MenuItem("Throws",          nullptr, m_throwsWin.open))      m_throwsWin.open      = !m_throwsWin.open;
            if (ImGui::MenuItem("Projectiles",      nullptr, m_projectileWin.open)) m_projectileWin.open  = !m_projectileWin.open;
            if (ImGui::MenuItem("Input Sequences",  nullptr, m_inputSeqWin.open))  m_inputSeqWin.open    = !m_inputSeqWin.open;
            if (ImGui::MenuItem("Parryable Moves",  nullptr, m_parryWinOpen))      m_parryWinOpen        = !m_parryWinOpen;
            if (ImGui::MenuItem("Dialogues",        nullptr, m_dialogueWinOpen))   m_dialogueWinOpen     = !m_dialogueWinOpen;
            {
                // UE Data: character BP / effect data asset (polaris/effect.json, can be created from
                // defaults in the window) + cinematics (polaris/cinematic.json, created at extraction).
                if (ImGui::MenuItem("UE Data",      nullptr, m_cineWinOpen))       m_cineWinOpen         = !m_cineWinOpen;
            }
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Tools"))
    {
        if (ImGui::MenuItem("Animation Manager", nullptr, m_animMgrVisible)) {
            m_animMgrVisible = !m_animMgrVisible;
            if (m_animMgrVisible && m_animMgr) m_animMgr->Show();
        }
        if (ImGui::MenuItem("Reference Finder", nullptr, m_refFinder.open))
            m_refFinder.open = !m_refFinder.open;
        if (ImGui::MenuItem("Movelist Editor", nullptr, m_mvlWin.open))
            m_mvlWin.open = !m_mvlWin.open;
        ImGui::Separator();
        if (ImGui::MenuItem("Command Creator")) {
            m_cmdCreator.pendingOpen      = true;
            m_cmdCreator.callerViewportId = ImGui::GetWindowViewport()->ID;
            m_cmdCreator.value            = 0;
            m_cmdCreator.target           = nullptr;
            m_cmdCreator.dirtyFlag        = nullptr;
            m_cmdCreator.activeTab        = 0;
        }
        ImGui::EndMenu();
    }

    const bool importMenuOpen = ImGui::BeginMenu("Import Motbin");
    ImGui::SetItemTooltip(
        "Imports Motbin data only.\n"
        "For animation (anmbin) changes, reload the moveset via TkModLoader.");
    if (importMenuOpen)
    {
        if (ImGui::MenuItem("Player 1"))
            ImportToPlayer(0);
        ImGui::SetItemTooltip(
            "Imports Motbin data only.\n"
            "For animation (anmbin) changes, reload the moveset via TkModLoader.");
        if (ImGui::MenuItem("Player 2"))
            ImportToPlayer(1);
        ImGui::SetItemTooltip(
            "Imports Motbin data only.\n"
            "For animation (anmbin) changes, reload the moveset via TkModLoader.");
        ImGui::Separator();
        if (ImGui::MenuItem("Restore Player 1", nullptr, false, MovesetInjector::CanRestore(0)))
            RestorePlayer(0);
        if (ImGui::MenuItem("Restore Player 2", nullptr, false, MovesetInjector::CanRestore(1)))
            RestorePlayer(1);
        ImGui::EndMenu();
    }

    // Live-editing status (not a toggle — Import enables, structural edits / Restore disable).
    {
        const float labelW = ImGui::CalcTextSize(
            m_liveEditingEnabled ? "Live Editing Enabled" : "Live Editing Disabled").x;
        const float avail = ImGui::GetContentRegionAvail().x;
        if (avail > labelW + 12.f)
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - labelW);

        if (m_liveEditingEnabled)
        {
            ImGui::TextColored(ImVec4(0.35f, 1.f, 0.45f, 1.f), "Live Editing Enabled");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                const char* p = (m_liveEditPlayerId == 0) ? "P1"
                              : (m_liveEditPlayerId == 1) ? "P2" : "?";
                ImGui::SetTooltip(
                    "Editor is synced with the injected Motbin on %s.\n"
                    "Insert / Remove / Duplicate any list row disables this.",
                    p);
            }
        }
        else
        {
            ImGui::TextColored(ImVec4(1.f, 0.55f, 0.35f, 1.f), "Live Editing Disabled");
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip(
                    "Import Motbin to sync the editor with the game and enable live editing.\n"
                    "Insert / Remove / Duplicate list rows (or Restore) disable it.");
            }
        }
    }

    ImGui::EndMenuBar();
}

// -------------------------------------------------------------
//  Editor-only persistent data (.tkedit/editor_datas.json)
// -------------------------------------------------------------

// -------------------------------------------------------------
//  TryInitAnimNameDB
//  Load .tkedit/anim_names.json if it exists, otherwise build
//  it from moveset.anmbin + motbin anim_keys and save.
// -------------------------------------------------------------

void MovesetEditorWindow::TryInitAnimNameDB()
{
    if (!m_data.loaded) return;

    std::string anmbinPath = m_data.folderPath;
    if (!anmbinPath.empty() && anmbinPath.back() != '\\' && anmbinPath.back() != '/')
        anmbinPath += '\\';
    anmbinPath += "moveset.anmbin";

    if (m_animNameDB.Load(m_data.folderPath))
    {
        // JSON loaded. Scan pool[0] for embedded entries not yet in DB.
        // This recovers custom animations (e.g. "testanim") that were added via Refresh
        // but not persisted to JSON due to a prior bug (Save() excluded non-anim_N names).
        // Recovered entries get a pool-index fallback name ("anim_K") which is functional;
        // newly added files will use the correct custom name via the fixed Save().
        AnmbinData anmbin = LoadAnmbin(anmbinPath);
        if (anmbin.loaded)
        {
            const auto& pool = anmbin.pool[0];
            for (int j = 0; j < (int)pool.size(); ++j)
            {
                if (pool[j].animDataPtr == 0) continue; // com ref, already named

                // Build expected name for this pool index.
                char name[64];
                if (!m_data.charaCode.empty())
                    snprintf(name, sizeof(name), "anim_%s_%d", m_data.charaCode.c_str(), j);
                else
                    snprintf(name, sizeof(name), "anim_%d", j);

                // If the index-based name is already in DB, this entry is covered.
                // (Do NOT check by hash here — pool animKey != motbin anim_key for original
                //  game entries, so an hash-based check would always miss and corrupt the JSON.)
                uint32_t existingKey;
                if (m_animNameDB.NameToAnimKey(name, existingKey)) continue;

                // Also skip if the hash is already known under a custom name (e.g. "mytest").
                uint32_t h = static_cast<uint32_t>(pool[j].animKey & 0xFFFFFFFF);
                if (!m_animNameDB.AnimKeyToName(h).empty()) continue;

                // Genuinely missing entry (custom file not yet in DB): add as fallback.
                m_animNameDB.AddEntry(m_data.folderPath, name, h);
            }

            // Prune orphaned name entries left in the JSON by removed animations:
            // keys no longer present in any anmbin pool AND not referenced by any move.
            // Runs once, when the moveset editor opens. Original-anim names key off the
            // motbin anim_key (= a move's anim_key), so both pool keys and move keys are valid.
            std::unordered_set<uint32_t> validKeys;
            for (int c = 0; c < 6; ++c)
                for (const auto& e : anmbin.pool[c])
                    validKeys.insert(static_cast<uint32_t>(e.animKey & 0xFFFFFFFF));
            for (const auto& mv : m_data.moves)
                validKeys.insert(mv.anim_key);
            m_animNameDB.PruneToValidKeys(m_data.folderPath, validKeys);
        }
        return;
    }

    // JSON not found — build it from anmbin + motbin anim_keys and save.
    AnmbinData anmbin = LoadAnmbin(anmbinPath);
    if (anmbin.loaded)
    {
        std::vector<uint32_t> keys;
        keys.reserve(m_data.moves.size());
        for (const auto& mv : m_data.moves)
            keys.push_back(mv.anim_key);
        m_animNameDB.BuildAndSave(m_data.folderPath, anmbin, keys, m_data.charaCode);
    }
}

// -------------------------------------------------------------

void MovesetEditorWindow::LoadEditorDatas()
{
    std::string path = m_data.folderPath;
    if (!path.empty() && path.back() != '\\' && path.back() != '/')
        path += '\\';
    path += ".tkedit\\editor_datas.json";

    std::ifstream f(path);
    if (!f.is_open()) return;

    std::string content((std::istreambuf_iterator<char>(f)),
                         std::istreambuf_iterator<char>());

    // Minimal hand-rolled JSON parse for "custom_names": { "0": "name", ... }
    auto findKey = [&](const std::string& s, const std::string& key) -> size_t {
        std::string quoted = "\"" + key + "\"";
        return s.find(quoted);
    };

    size_t cnPos = findKey(content, "custom_names");
    if (cnPos == std::string::npos) return;

    size_t braceOpen = content.find('{', cnPos);
    if (braceOpen == std::string::npos) return;
    size_t braceClose = content.find('}', braceOpen);
    if (braceClose == std::string::npos) return;

    std::string obj = content.substr(braceOpen + 1, braceClose - braceOpen - 1);

    // Parse "idx": "name" pairs
    size_t pos = 0;
    while (pos < obj.size())
    {
        size_t q1 = obj.find('"', pos);
        if (q1 == std::string::npos) break;
        size_t q2 = obj.find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        std::string idxStr = obj.substr(q1 + 1, q2 - q1 - 1);

        size_t colon = obj.find(':', q2 + 1);
        if (colon == std::string::npos) break;
        size_t q3 = obj.find('"', colon + 1);
        if (q3 == std::string::npos) break;
        size_t q4 = obj.find('"', q3 + 1);
        if (q4 == std::string::npos) break;
        std::string nameStr = obj.substr(q3 + 1, q4 - q3 - 1);

        int idx = std::stoi(idxStr);
        m_customNames[idx] = nameStr;
        if (idx >= 0 && idx < (int)m_data.moves.size())
            m_data.moves[idx].displayName = nameStr;

        pos = q4 + 1;
    }
}

void MovesetEditorWindow::SaveEditorDatas()
{
    std::string dir = m_data.folderPath;
    if (!dir.empty() && dir.back() != '\\' && dir.back() != '/')
        dir += '\\';
    dir += ".tkedit";

    CreateDirectoryA(dir.c_str(), nullptr);

    std::string path = dir + "\\editor_datas.json";
    std::ofstream f(path);
    if (!f.is_open()) return;

    f << "{\n  \"custom_names\": {";
    bool first = true;
    for (auto& kv : m_customNames)
    {
        if (!first) f << ",";
        // Escape backslash and quote in name
        std::string escaped;
        for (char c : kv.second)
        {
            if (c == '\\' || c == '"') escaped += '\\';
            escaped += c;
        }
        f << "\n    \"" << kv.first << "\": \"" << escaped << "\"";
        first = false;
    }
    f << "\n  }\n}\n";
}

void MovesetEditorWindow::SaveToFile()
{
    if (m_saveState == SaveState::Saving) return;

    // Persist cinematic overrides/added-slots alongside the moveset (main thread: small + avoids a
    // race with the Cinematics window reading m_cine while the background motbin save runs).
    if (m_cineLoaded) SaveCineManifest(m_data.folderPath, m_cine);
    if (m_fxLoaded && m_fx.loaded)  SaveEffectManifest(m_data.folderPath, m_fx);
    if (m_fxLoaded && m_snd.loaded) SaveSoundManifest(m_data.folderPath, m_snd);
    SaveMvl();   // moveset.mvl (Movelist Editor), only when edited

    m_saveState = SaveState::Saving;

    // Run save on a background thread so the UI keeps rendering.
    // The dim overlay blocks user interaction while the future runs.
    m_saveFuture = std::async(std::launch::async, [this]()
    {
        SaveMotbin(m_data);
        if (m_animNameDB.IsLoaded())
        {
            std::string anmbinErr;
            RebuildAnmbin(m_data.folderPath, m_animNameDB, m_data.moves, anmbinErr);
        }
    });
}

void MovesetEditorWindow::ShowImportAlert(const std::string& message, bool ok)
{
    m_importAlertMsg     = message;
    m_importAlertOk      = ok;
    m_importAlertOpen    = true;
    m_importAlertPending = true; // re-open popup every time (OpenPopup is one-shot)
}

void MovesetEditorWindow::EnableLiveEditing(int playerId)
{
    m_liveEditingEnabled = true;
    m_liveEditPlayerId   = playerId;
}

void MovesetEditorWindow::DisableLiveEditing()
{
    m_liveEditingEnabled = false;
    m_liveTouch          = LiveTouch::None;
    // Keep m_liveEditPlayerId for tooltip context after disable.
}

void MovesetEditorWindow::QueueLiveTouch(LiveTouch kind, uint32_t idx, uint32_t idx2)
{
    if (!m_liveEditingEnabled || kind == LiveTouch::None) return;
    if (m_liveTouch != LiveTouch::None && m_liveTouch != kind)
        FlushLiveTouch();
    m_liveTouch     = kind;
    m_liveTouchIdx  = idx;
    m_liveTouchIdx2 = idx2;
}

void MovesetEditorWindow::NoteLiveMoveEdit()
{
    if (m_liveNoteMoveIdx >= 0)
        QueueLiveTouch(LiveTouch::Move, static_cast<uint32_t>(m_liveNoteMoveIdx));
}

void MovesetEditorWindow::FlushLiveTouch()
{
    if (!m_liveEditingEnabled || m_liveTouch == LiveTouch::None)
    {
        m_liveTouch = LiveTouch::None;
        return;
    }

    using Fn = bool (*)(const MotbinData&, int, uint32_t);
    Fn fn = nullptr;
    switch (m_liveTouch)
    {
    case LiveTouch::Move:          fn = &MotbinLivePatch::WriteMove; break;
    case LiveTouch::Requirement:   fn = &MotbinLivePatch::WriteRequirement; break;
    case LiveTouch::Cancel:        fn = &MotbinLivePatch::WriteCancel; break;
    case LiveTouch::GroupCancel:   fn = &MotbinLivePatch::WriteGroupCancel; break;
    case LiveTouch::CancelExtra:   fn = &MotbinLivePatch::WriteCancelExtra; break;
    case LiveTouch::HitCondition:  fn = &MotbinLivePatch::WriteHitCondition; break;
    case LiveTouch::Reaction:      fn = &MotbinLivePatch::WriteReaction; break;
    case LiveTouch::Pushback:      fn = &MotbinLivePatch::WritePushback; break;
    case LiveTouch::PushbackExtra: fn = &MotbinLivePatch::WritePushbackExtra; break;
    case LiveTouch::ExtraProp:     fn = &MotbinLivePatch::WriteExtraProp; break;
    case LiveTouch::StartProp:     fn = &MotbinLivePatch::WriteStartProp; break;
    case LiveTouch::EndProp:       fn = &MotbinLivePatch::WriteEndProp; break;
    case LiveTouch::Voiceclip:     fn = &MotbinLivePatch::WriteVoiceclip; break;
    case LiveTouch::Input:         fn = &MotbinLivePatch::WriteInput; break;
    case LiveTouch::InputSequence: fn = &MotbinLivePatch::WriteInputSequence; break;
    case LiveTouch::Projectile:    fn = &MotbinLivePatch::WriteProjectile; break;
    case LiveTouch::ThrowExtra:    fn = &MotbinLivePatch::WriteThrowExtra; break;
    case LiveTouch::Throw:         fn = &MotbinLivePatch::WriteThrow; break;
    case LiveTouch::Parryable:     fn = &MotbinLivePatch::WriteParryable; break;
    case LiveTouch::Dialogue:      fn = &MotbinLivePatch::WriteDialogue; break;
    default: break;
    }

    const LiveTouch kind = m_liveTouch;
    const uint32_t i0 = m_liveTouchIdx;
    const uint32_t i1 = m_liveTouchIdx2;
    m_liveTouch = LiveTouch::None;

    if (!fn) return;
    bool ok = fn(m_data, m_liveEditPlayerId, i0);
    if (ok && i1 != 0xFFFFFFFFu)
        ok = fn(m_data, m_liveEditPlayerId, i1);
    if (!ok)
        DisableLiveEditing();
    (void)kind;
}

void MovesetEditorWindow::ImportToPlayer(int playerId)
{
    auto result = MovesetInjector::Inject(m_data, playerId, 0, true);
    if (result.ok)
        EnableLiveEditing(playerId);
    ShowImportAlert(result.message, result.ok);
}

void MovesetEditorWindow::RestorePlayer(int playerId)
{
    if (!MovesetInjector::CanRestore(playerId))
        return;
    auto result = MovesetInjector::Restore(playerId);
    if (result.ok)
        DisableLiveEditing();
    ShowImportAlert(result.message, result.ok);
}

void MovesetEditorWindow::RequestClose()
{
    if (m_dirty)
        m_pendingClose = true;
    else
        m_open = false;
}

void MovesetEditorWindow::RenderImportAlertModal()
{
    if (!m_importAlertOpen && !m_importAlertPending) return;

    ImGuiViewport* edVp = (m_viewportId != 0) ? ImGui::FindViewportByID(m_viewportId) : nullptr;
    if (!edVp) edVp = ImGui::GetMainViewport();
    const ImVec2 vpPos  = edVp->Pos;
    const ImVec2 vpSize = edVp->Size;
    const ImVec2 center(vpPos.x + vpSize.x * 0.5f, vpPos.y + vpSize.y * 0.5f);

    // Same host-window + OpenPopup pattern as remove/insert dialogs so the
    // alert re-opens every import (plain Begin windows only worked once).
    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar     | ImGuiWindowFlags_NoResize    |
        ImGuiWindowFlags_NoMove         | ImGuiWindowFlags_NoDocking   |
        ImGuiWindowFlags_NoSavedSettings| ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoNav          | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoBackground   | ImGuiWindowFlags_NoMouseInputs;
    ImGui::SetNextWindowViewport(edVp->ID);
    ImGui::SetNextWindowPos(ImVec2(vpPos.x - 100.f, vpPos.y - 100.f));
    ImGui::SetNextWindowSize(ImVec2(1.f, 1.f));
    ImGui::Begin(WinId("##imp_dlg_host").c_str(), nullptr, kHostFlags);

    if (m_importAlertPending)
    {
        ImGui::OpenPopup(WinId("##imp_alert").c_str());
        m_importAlertPending = false;
    }

    const float pad   = ImGui::GetStyle().WindowPadding.x;
    const float lineH = ImGui::GetTextLineHeightWithSpacing();
    const float wrapW = 360.f;
    const ImVec2 textSz = ImGui::CalcTextSize(m_importAlertMsg.c_str(), nullptr, false, wrapW);
    const float boxW  = wrapW + pad * 2.f + 16.f;
    const float boxH  = textSz.y + lineH * 2.f + pad * 2.f + 16.f;

    constexpr ImGuiWindowFlags kDlgFlags =
        ImGuiWindowFlags_NoTitleBar     | ImGuiWindowFlags_NoResize    |
        ImGuiWindowFlags_NoMove         | ImGuiWindowFlags_NoDocking   |
        ImGuiWindowFlags_NoSavedSettings| ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoNav;

    ImGui::SetNextWindowViewport(edVp->ID);
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(boxW, boxH), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.96f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.f, 0.f, 0.f, 0.28f));
    if (ImGui::BeginPopupModal(WinId("##imp_alert").c_str(), nullptr, kDlgFlags))
    {
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGui::SetCursorPosY(ImGui::GetStyle().WindowPadding.y + 4.f);

        const ImVec4 col = m_importAlertOk
            ? ImVec4(0.35f, 1.f, 0.45f, 1.f)
            : ImVec4(1.f, 0.55f, 0.35f, 1.f);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrapW);
        ImGui::TextUnformatted(m_importAlertMsg.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        if (ImGui::Button("OK", ImVec2(80, 0)))
        {
            m_importAlertOpen = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
        else
        {
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            // Popup closed externally (e.g. ESC) → clear so next import can reopen.
            if (m_importAlertOpen)
                m_importAlertOpen = false;
        }

    ImGui::End(); // ##imp_dlg_host
}

void MovesetEditorWindow::RenderCloseConfirmModal()
{
    if (!m_pendingClose) return;

    ImGuiViewport* edVp = (m_viewportId != 0) ? ImGui::FindViewportByID(m_viewportId) : nullptr;
    if (!edVp) edVp = ImGui::GetMainViewport();
    const ImVec2 vpPos  = edVp->Pos;
    const ImVec2 vpSize = edVp->Size;
    const ImVec2 center(vpPos.x + vpSize.x * 0.5f, vpPos.y + vpSize.y * 0.5f);

    constexpr ImGuiWindowFlags kOvFlags =
        ImGuiWindowFlags_NoTitleBar     | ImGuiWindowFlags_NoResize    |
        ImGuiWindowFlags_NoMove         | ImGuiWindowFlags_NoDocking   |
        ImGuiWindowFlags_NoSavedSettings| ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoNav          | ImGuiWindowFlags_NoFocusOnAppearing;

    ImGui::SetNextWindowViewport(edVp->ID);
    ImGui::SetNextWindowPos(vpPos);
    ImGui::SetNextWindowSize(vpSize);
    ImGui::SetNextWindowBgAlpha(0.28f);
    ImGui::Begin(WinId("##cls_dim").c_str(), nullptr, kOvFlags);
    ImGui::End();

    const float pad   = ImGui::GetStyle().WindowPadding.x;
    const float lineH = ImGui::GetTextLineHeightWithSpacing();
    const float boxW  = 260.f;
    const float boxH  = lineH * 4.f + pad * 2.f + 8.f;

    ImGui::SetNextWindowViewport(edVp->ID);
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(boxW, boxH), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.96f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
    ImGui::Begin(WinId("##cls_box").c_str(), nullptr, kOvFlags);
    ImGui::PopStyleVar();
    ImGui::SetCursorPosY(ImGui::GetStyle().WindowPadding.y + 4.f);
    ImGui::Text("You have unsaved changes.");
    ImGui::Text("Save before closing?");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    if (ImGui::Button("Save", ImVec2(76, 0)))
    {
        if (m_cineLoaded) SaveCineManifest(m_data.folderPath, m_cine);
        if (m_fxLoaded && m_fx.loaded)  SaveEffectManifest(m_data.folderPath, m_fx);
        if (m_fxLoaded && m_snd.loaded) SaveSoundManifest(m_data.folderPath, m_snd);
        SaveMvl();
        if (SaveMotbin(m_data)) m_dirty = false;
        if (m_animNameDB.IsLoaded())
        {
            std::string anmbinErr;
            RebuildAnmbin(m_data.folderPath, m_animNameDB, m_data.moves, anmbinErr);
        }
        m_open = false;
        m_pendingClose = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("Don't Save", ImVec2(76, 0)))
    {
        m_open = false;
        m_pendingClose = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(76, 0)))
        m_pendingClose = false;
    ImGui::End();
}

// -------------------------------------------------------------
//  Save overlay + popup pair
//  Two-frame sequence:
//    Frame 0: overlay shown, "저장 중..." modal opened (save NOT done yet)
//    Frame 1: inside modal, actual save executed, modal closed
//    Frame 2: "저장 완료" modal opened, overlay gone
//             closes on any left-click (skips first frame to avoid same-click)
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSavePopups()
{
    if (m_saveState == SaveState::Idle) return;

    ImGuiViewport* edVp = (m_viewportId != 0) ? ImGui::FindViewportByID(m_viewportId) : nullptr;
    if (!edVp) edVp = ImGui::GetMainViewport();
    const ImVec2 vpPos  = edVp->Pos;
    const ImVec2 vpSize = edVp->Size;
    const ImVec2 vpMax(vpPos.x + vpSize.x, vpPos.y + vpSize.y);
    const ImVec2 center(vpPos.x + vpSize.x * 0.5f, vpPos.y + vpSize.y * 0.5f);

    ImDrawList* dl = ImGui::GetForegroundDrawList(edVp);

    // Dim overlay drawn directly — never suppressed by ImGui window management.
    dl->AddRectFilled(vpPos, vpMax, IM_COL32(0, 0, 0, 72));

    const float pad   = ImGui::GetStyle().WindowPadding.x;
    const float lineH = ImGui::GetTextLineHeightWithSpacing();
    const float fontSize = ImGui::GetFontSize();

    if (m_saveState == SaveState::Saving)
    {
        bool done = m_saveFuture.valid() &&
                    m_saveFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready;

        static const char* kSpin = "|/-\\";
        const int spinIdx = done ? 0 : (static_cast<int>(ImGui::GetTime() * 8.0) & 3);
        char spinMsg[64];
        snprintf(spinMsg, sizeof(spinMsg), "%c  Saving...", kSpin[spinIdx]);

        // Draw Saving box via ImGui window (works fine on all frames).
        constexpr ImGuiWindowFlags kOvFlags =
            ImGuiWindowFlags_NoTitleBar     | ImGuiWindowFlags_NoResize    |
            ImGuiWindowFlags_NoMove         | ImGuiWindowFlags_NoDocking   |
            ImGuiWindowFlags_NoSavedSettings| ImGuiWindowFlags_NoScrollbar |
            ImGuiWindowFlags_NoNav          | ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoCollapse;
        const float boxW = ImGui::CalcTextSize(spinMsg).x + pad * 2.f + 16.f;
        ImGui::SetNextWindowViewport(edVp->ID);
        ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(boxW, lineH + pad * 2.f + 8.f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.96f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
        ImGui::Begin(WinId("##sv_spin").c_str(), nullptr, kOvFlags);
        ImGui::PopStyleVar();
        ImGui::SetCursorPosY(ImGui::GetStyle().WindowPadding.y + 4.f);
        ImGui::Text("%s", spinMsg);
        ImGui::End();

        if (done)
        {
            try { m_saveFuture.get(); } catch (...) {}
            m_dirty        = false;
            m_saveState    = SaveState::Done;
            // The save re-patched moveset.anmbin from the motbin: reload the Animation Manager and
            // re-pair its move-key snapshot with the now-consistent moveList[0].
            if (m_animMgr)
            {
                std::vector<uint32_t> keys;
                keys.reserve(m_data.moves.size());
                for (const auto& mv : m_data.moves) keys.push_back(mv.anim_key);
                m_animMgr->SetMotbinAnimKeys(keys);
                m_animMgr->ForceReload();
            }
            m_doneShowTime = ImGui::GetTime();
        }
    }
    else // SaveState::Done — draw entirely via foreground draw list (bypasses ImGui window state)
    {
        const char* msg  = "Saved";
        const char* hint = "(click to close)";
        const ImVec2 szMsg  = ImGui::CalcTextSize(msg);
        const ImVec2 szHint = ImGui::CalcTextSize(hint);
        const float innerW = (szMsg.x > szHint.x ? szMsg.x : szHint.x);
        const float boxW   = innerW + pad * 2.f + 16.f;
        const float boxH   = lineH * 2.f + pad * 2.f + 8.f;
        const ImVec2 bMin(center.x - boxW * 0.5f, center.y - boxH * 0.5f);
        const ImVec2 bMax(bMin.x + boxW, bMin.y + boxH);

        dl->AddRectFilled(bMin, bMax, IM_COL32(30, 30, 30, 245), 6.f);
        dl->AddRect      (bMin, bMax, IM_COL32(120, 120, 120, 200), 6.f);

        const float textX = bMin.x + (boxW - szMsg.x)  * 0.5f;
        const float hintX = bMin.x + (boxW - szHint.x) * 0.5f;
        const float textY = bMin.y + pad + 4.f;
        const float hintY = textY + lineH;

        dl->AddText(ImGui::GetFont(), fontSize,
                    ImVec2(textX, textY), IM_COL32(90, 255, 128, 255), msg);
        dl->AddText(ImGui::GetFont(), fontSize * 0.9f,
                    ImVec2(hintX, hintY), IM_COL32(160, 160, 160, 200), hint);

        // Skip first ~0.3 s to avoid closing on the same click that opened Done.
        if (ImGui::GetTime() - m_doneShowTime > 0.3 &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            m_saveState = SaveState::Idle;
    }
}

// -------------------------------------------------------------
//  Requirements subwindow  (3-panel: outer groups | inner items | detail)
//  Outer groups: sequences ending with req==1100
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSubWin_Requirements()
{
    if (!m_reqWinOpen) return;
    // Bring-to-front: skip one frame so the window re-appears and ImGui auto-focuses it
    // (reliable even when it was already open / behind another / in a separate viewport).
    if (m_reqWinFocus) { m_reqWinFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("Requirements", 650.0f, 400.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Requirements##blkwin").c_str(), &m_reqWinOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    auto& blk = m_data.requirementBlock;
    const uint32_t reqEnd = GameStatic::Get().data.reqListEnd;
    auto mkGroups = [&]{ return ComputeGroups(blk, +[](const ParsedRequirement& r)->bool{ return r.req==GameStatic::Get().data.reqListEnd; }); };
    auto groups = mkGroups();
    float& outerW = SectionW("req_outer", 180.0f);
    float& innerW = SectionW("req_inner", 180.0f);

    // ---- Outer list ----
    ImGui::BeginChild("##req_outer", ImVec2(outerW, 0.0f), true);
    {
        ImGui::TextDisabled("Requirement Lists (%d)", (int)groups.size());        ImGui::Separator();

        ListAction outerAct = ListAction::None;

        ImGui::BeginChild("##req_outer_sl", ImVec2(0, 0), false);
        for (int gi = 0; gi < (int)groups.size(); ++gi) {
            uint32_t items = groups[gi].second;
            char lbl[48]; snprintf(lbl, sizeof(lbl), "#%u  %u items##rg%d", groups[gi].first, items, gi);
            ImGui::PushID(gi);
            bool s = (m_reqWinSel.outer == gi);
            if (ImGui::Selectable(lbl, s)) { m_reqWinSel.outer = gi; m_reqWinSel.inner = 0; }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { m_reqWinSel.outer = gi; m_reqWinSel.inner = 0; }
            ListAction a = OuterListContextMenu("Requirement-list");
            if (a != ListAction::None) outerAct = a;
            if (s && m_reqWinSel.scrollOuter) { ImGui::SetScrollHereY(0.5f); m_reqWinSel.scrollOuter = false; }
            ImGui::PopID();
        }
        { ListAction a = OuterListBgMenu("##req_outer_bg", "Requirement-list"); if (a != ListAction::None) outerAct = a; }
        ImGui::EndChild();

        bool hasOuter = (m_reqWinSel.outer < (int)groups.size());
        if (outerAct == ListAction::Insert) {
            DisableLiveEditing();
            uint32_t insertPos = hasOuter
                ? groups[m_reqWinSel.outer].first + groups[m_reqWinSel.outer].second
                : (uint32_t)blk.size();
            ParsedRequirement term{}; term.req = reqEnd;
            blk.insert(blk.begin() + insertPos, term);
            FixupRef_Requirement(m_data, insertPos, true);
            m_reqWinSel.outer = hasOuter ? m_reqWinSel.outer + 1 : 0;
            m_reqWinSel.inner = 0; m_dirty = true;
            groups = mkGroups();
        } else if (outerAct == ListAction::Duplicate && hasOuter) {
            DisableLiveEditing();
            uint32_t gf = groups[m_reqWinSel.outer].first, gc = groups[m_reqWinSel.outer].second;
            for (uint32_t k = 0; k < gc; ++k) blk.push_back(blk[gf + k]);
            m_dirty = true; groups = mkGroups();
        } else if (outerAct == ListAction::Remove && hasOuter) {
            uint32_t gf = groups[m_reqWinSel.outer].first, gc = groups[m_reqWinSel.outer].second;
            uint32_t refs = CountRefs_Requirement(m_data, gf);
            int co = m_reqWinSel.outer;
            auto doRem = [this, gf, gc, co]() {
                for (int i = (int)gc - 1; i >= 0; --i) {
                    uint32_t pos = gf + (uint32_t)i;
                    FixupRef_Requirement(m_data, pos, false);
                    m_data.requirementBlock.erase(m_data.requirementBlock.begin() + pos);
                }
                m_reqWinSel.outer = (std::max)(0, co - 1); m_reqWinSel.inner = 0; m_dirty = true;
                DisableLiveEditing();
            };
            if (refs > 0) {
                snprintf(m_removeConfirm.message, sizeof(m_removeConfirm.message),
                    "Requirement-list at index %u is referenced by %u location(s).\nRemove anyway?", gf, refs);
                m_removeConfirm.onConfirm = doRem; m_removeConfirm.callerViewportId = ImGui::GetWindowViewport()->ID; m_removeConfirm.pending = true;
            } else { doRem(); groups = mkGroups(); }
        }
    }
    ImGui::EndChild();
    VSplitter("##req_sp1", &outerW, 90.0f, 260.0f);

    groups = mkGroups();

    // ---- Inner list ----
    ImGui::BeginChild("##req_inner", ImVec2(innerW, 0.0f), true);
    {
        bool hasOuter = (m_reqWinSel.outer < (int)groups.size());

        int innerReal = hasOuter ? (int)groups[m_reqWinSel.outer].second - 1 : 0; // exclude [END]
        ImGui::TextDisabled("Requirements (%d)", innerReal < 0 ? 0 : innerReal);        ImGui::Separator();

        // Deferred per-row action (applied after the loop so we don't mutate mid-iteration).
        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        ImGui::BeginChild("##req_inner_sl", ImVec2(0, 0), false);
        hasOuter = (m_reqWinSel.outer < (int)groups.size());
        if (hasOuter) {
            uint32_t start = groups[m_reqWinSel.outer].first;
            uint32_t count = groups[m_reqWinSel.outer].second;   // includes [END]
            for (uint32_t k = 0; k < count; ++k) {
                uint32_t idx = start + k;
                if (idx >= (uint32_t)blk.size()) break;
                const ParsedRequirement& r = blk[idx];
                bool isTerm = (r.req == reqEnd);
                char lbl[192]; char reqBuf[32];
                if (r.req > 0x8000) snprintf(reqBuf, sizeof(reqBuf), "0x%.4X", r.req);
                else                snprintf(reqBuf, sizeof(reqBuf), "%u", r.req);
                if (isTerm) {
                    snprintf(lbl, sizeof(lbl), "#%u  [END]##ri%u", k, idx);
                } else {
                    const MovesetDataDict::ReqEntry* de = MovesetDataDict::Get().GetReq(r.req);
                    if (de && !de->condition.empty())
                        snprintf(lbl, sizeof(lbl), "#%u  %s: %s##ri%u", k, reqBuf, de->condition.c_str(), idx);
                    else
                        snprintf(lbl, sizeof(lbl), "#%u  %s##ri%u", k, reqBuf, idx);
                }
                ImGui::PushID((int)k);
                if (isTerm) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f,0.5f,0.5f,1.0f));
                bool sel = (m_reqWinSel.inner == (int)k);
                if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) m_reqWinSel.inner = (int)k;
                if (isTerm) ImGui::PopStyleColor();

                bool canUp   = !isTerm && k > 0;
                bool canDown = !isTerm && (int)k < (int)count - 2;   // not the item just before [END]
                bool canInsB = isTerm ? true : (k > 0);              // front real item: no insert-before
                bool canInsA = !isTerm;                              // [END]: no insert-after
                RowResult rr = ListRow(isTerm, canUp, canDown, !isTerm, !isTerm, canInsB, canInsA, sel);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = (int)k; pendInsAfter = rr.insertAfter; }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action ----
        if (pendAct != ListAction::None && hasOuter && pendK >= 0) {
            uint32_t gf = groups[m_reqWinSel.outer].first, gc = groups[m_reqWinSel.outer].second;
            ParsedRequirement nr{}; nr.req = 0;
            if (ApplyRowAction2Level(this, m_data, m_dirty, m_reqWinSel.inner, blk, gf, gc,
                                     pendAct, pendK, pendInsAfter,
                                     &FixupRef_Requirement, &CountRefs_Requirement, nr, "Requirement",
                                     LiveTouch::Requirement))
                groups = mkGroups();
        }
    }
    ImGui::EndChild();
    VSplitter("##req_sp2", &innerW, 90.0f, 140.0f);

    groups = mkGroups();

    // ---- Detail ----
    ImGui::BeginChild("##req_detail", ImVec2(0.0f, 0.0f), false);
    if (m_reqWinSel.outer < (int)groups.size()) {
        uint32_t start = groups[m_reqWinSel.outer].first;
        uint32_t idx = start + (uint32_t)m_reqWinSel.inner;
        if (idx < (uint32_t)blk.size()) {
            ParsedRequirement& r = blk[idx];
            const ImGuiStyle& sty = ImGui::GetStyle();
            static constexpr ImVec4 kBlockBg = {0.14f, 0.14f, 0.18f, 1.00f};
            static constexpr ImVec4 kTTCol   = {0.40f, 0.75f, 1.00f, 1.00f};

            // --- Block 1: req + dictionary info ---
            static constexpr ImVec4 kGreen = { 0.30f, 0.88f, 0.42f, 1.00f };
            static constexpr ImVec4 kRed   = { 0.90f, 0.30f, 0.30f, 1.00f };
            float reqBlockH = ImGui::GetTextLineHeight()
                + sty.ItemSpacing.y + ImGui::GetFrameHeight()
                + sty.ItemSpacing.y + ImGui::GetTextLineHeightWithSpacing() * 2.0f
                + sty.WindowPadding.y * 2.0f;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
            if (ImGui::BeginChild("##req_b1", ImVec2(-1.0f, reqBlockH), ImGuiChildFlags_Borders)) {
                bool isProp = r.req > 0x8000;
                const char* displayLabel = isProp ? ExtraPropLabel::Property : ReqLabel::Req;
                ImGui::TextDisabled("%s", displayLabel); ShowFieldTooltip(FieldTT::Req::Req);
                ImGui::SetNextItemWidth(-1.0f);
                int tmp = static_cast<int>(r.req);
                if (ImGui::InputInt("##req_val", &tmp, 0, 0))
                    { r.req = static_cast<uint32_t>(tmp); m_dirty = true; QueueLiveTouch(LiveTouch::Requirement, idx); }

                const MovesetDataDict::ReqEntry* de = MovesetDataDict::Get().GetReq(r.req);
                if (de) {
                    ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
                    const char* fmt = isProp ? "0x%X: %s" : "%u: %s";
                    ImGui::Text(fmt, r.req, de->condition.c_str());
                    ImGui::PopStyleColor();
                    if (!de->tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                        ImGui::SetTooltip("%s", de->tooltip.c_str());
                    if (!de->param.empty())
                        ImGui::TextDisabled("param: %s", de->param.c_str());
                    else
                        ImGui::TextDisabled(" ");
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, kRed);
                    const char* fmt = isProp ? "0x%X: Unknown" : "%u: Unknown";
                    ImGui::Text(fmt, r.req);
                    ImGui::PopStyleColor();
                    ImGui::TextDisabled(" ");
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();

            // --- Block 2: params ---
            float fieldRowH = ImGui::GetFrameHeight() + sty.ItemSpacing.y;
            float paramLabelRowH = ImGui::GetTextLineHeightWithSpacing();
            struct { int index; const char* label; uint32_t* val; const char* id; const FieldTooltip* tt; } rows[] = {
                { 0, ReqLabel::Param0, &r.param,  "##p0", &FieldTT::Req::Param0 },
                { 1, ReqLabel::Param1, &r.param2, "##p1", &FieldTT::Req::Param1 },
                { 2, ReqLabel::Param2, &r.param3, "##p2", &FieldTT::Req::Param2 },
                { 3, ReqLabel::Param3, &r.param4, "##p3", &FieldTT::Req::Param3 },
            };
            float paramBlockContentH = 0.0f;
            for (auto& row : rows) {
                paramBlockContentH += fieldRowH;
                const char* pl = MovesetDataDict::Get().GetParamLabel(r.req, row.index, *row.val);
                if (pl && pl[0])
                    paramBlockContentH += paramLabelRowH;
            }
            float paramBlockH = paramBlockContentH - sty.ItemSpacing.y + sty.WindowPadding.y * 2.0f;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
            if (ImGui::BeginChild("##req_b2", ImVec2(-1.0f, paramBlockH), ImGuiChildFlags_Borders)) {
                constexpr ImGuiTableFlags kTF = ImGuiTableFlags_SizingFixedFit;
                if (ImGui::BeginTable("##req_params", 2, kTF, ImVec2(-1.0f, 0.0f))) {
                    ImGui::TableSetupColumn("##lbl", ImGuiTableColumnFlags_WidthFixed);
                    ImGui::TableSetupColumn("##val", ImGuiTableColumnFlags_WidthStretch);

                    for (auto& row : rows) {
                        const char* paramLabel = MovesetDataDict::Get().GetParamLabel(r.req, row.index, *row.val);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", row.label); ShowFieldTooltip(*row.tt);
                        ImGui::TableSetColumnIndex(1);
                        ImGui::SetNextItemWidth(-1.0f);
                        int tmp = static_cast<int>(*row.val);
                        if (ImGui::InputInt(row.id, &tmp, 0, 0))
                            { *row.val = static_cast<uint32_t>(tmp); m_dirty = true; QueueLiveTouch(LiveTouch::Requirement, idx); }

                        if (paramLabel && paramLabel[0]) {
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(1);
                            ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
                            ImGui::TextUnformatted(paramLabel);
                            ImGui::PopStyleColor();
                        }
                    }
                    ImGui::EndTable();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();

        }
    }
    ImGui::EndChild();

    ImGui::End();
}

// -------------------------------------------------------------
//  Cancels subwindow  (3-panel cancel + 3-panel group-cancel + extradata column)
// -------------------------------------------------------------

void MovesetEditorWindow::RenderCancelInnerDetail(
    ParsedCancel& c, int localIdx, uint32_t blockIdx,
    const std::vector<std::pair<uint32_t,uint32_t>>& gcGroups)
{
    const ImGuiStyle& sty = ImGui::GetStyle();
    static constexpr ImVec4 kBlockBg = {0.14f, 0.14f, 0.18f, 1.00f};
    static constexpr ImVec4 kGreen   = {0.55f, 0.85f, 0.55f, 1.0f};
    static constexpr ImVec4 kPink    = {1.00f, 0.50f, 0.65f, 1.0f};
    static constexpr ImVec4 kTTCol   = {0.40f, 0.75f, 1.00f, 1.00f};

    // GoButton: custom InvisibleButton rendering identical to RenderSection_Overview
    const float kArrowW = ImGui::GetFrameHeight() * 0.38f;
    const float kBtnW   = ImGui::CalcTextSize("Go ").x + kArrowW
                        + sty.FramePadding.x * 2.0f + 4.0f;

    auto GoButton = [&](const char* id, bool valid) -> bool {
        if (!valid) ImGui::BeginDisabled();
        const float  h   = ImGui::GetFrameHeight();
        bool clicked     = ImGui::InvisibleButton(id, ImVec2(kBtnW, h));
        const ImVec2 p0  = ImGui::GetItemRectMin();
        const ImVec2 p1  = ImGui::GetItemRectMax();
        const bool   hov = ImGui::IsItemHovered();
        const bool   act = ImGui::IsItemActive();
        ImDrawList*  dl  = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1,
            ImGui::GetColorU32(act ? ImGuiCol_ButtonActive : hov ? ImGuiCol_ButtonHovered : ImGuiCol_Button),
            sty.FrameRounding);
        dl->AddRect(p0, p1, ImGui::GetColorU32(ImGuiCol_Border), sty.FrameRounding);
        const ImU32  col    = ImGui::GetColorU32(ImGuiCol_Text);
        const char*  txt    = "Go ";
        const ImVec2 txtSz  = ImGui::CalcTextSize(txt);
        const float  totalW = txtSz.x + kArrowW;
        const float  startX = p0.x + (kBtnW - totalW) * 0.5f;
        const float  midY   = (p0.y + p1.y) * 0.5f;
        const float  arrowH = h * 0.30f;
        dl->AddText(ImVec2(startX, midY - txtSz.y * 0.5f), col, txt);
        dl->AddTriangleFilled(
            ImVec2(startX + txtSz.x,           midY - arrowH * 0.5f),
            ImVec2(startX + txtSz.x,           midY + arrowH * 0.5f),
            ImVec2(startX + txtSz.x + kArrowW, midY), col);
        if (!valid) ImGui::EndDisabled();
        return clicked && valid;
    };

    // --- Block 1: command / extradata / requirements / move ---
    // Height (now includes parsed command display): 5 × (TextLineH + FrameH + spacing×2) − spacing + padding×2
    // (Parsed command adds another text row.)
    float fH1     = ImGui::GetTextLineHeight() + ImGui::GetFrameHeight() + sty.ItemSpacing.y * 2.0f;
    float block1H = fH1 * 5.0f - sty.ItemSpacing.y + sty.WindowPadding.y * 2.0f;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
    if (ImGui::BeginChild("##cdt_b1", ImVec2(-1.0f, block1H), ImGuiChildFlags_Borders))
    {
        // command (hex64, no navigation)
        ImGui::TextDisabled("%s", CancelLabel::Command); ShowFieldTooltip(FieldTT::Cancel::Command);
        ImGui::SetNextItemWidth(-1.0f);
        char cmdBuf[22]; snprintf(cmdBuf, sizeof(cmdBuf), "0x%016llX", (unsigned long long)c.command);
        ImGui::InputText("##cmd", cmdBuf, sizeof(cmdBuf));
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            const char* p = cmdBuf;
            if (p[0]=='0' && (p[1]=='x'||p[1]=='X')) p += 2;
            c.command = (uint64_t)strtoull(p, nullptr, 16);
            m_dirty = true;
        }

        // Display parsed command string using LabelDB; Go → Input Sequences when applicable
        ImGui::Text("Command: %s", LabelDB::ParseCommand(c.command));
        {
            // Input-sequence command: button half clear, direction >= InputSeqStart
            const uint32_t direction = (uint32_t)(c.command & 0xffffffffu);
            const uint32_t button    = (uint32_t)(c.command >> 32);
            const uint32_t seqBase   = GameStatic::Get().data.inputSeqStart;
            if (button == 0 && direction >= seqBase) {
                const uint32_t seqIdx = direction - seqBase;
                const bool seqValid = seqIdx < (uint32_t)m_data.inputSequenceBlock.size();
                ImGui::SameLine();
                if (GoButton("##iseq_go", seqValid)) {
                    m_inputSeqWin.sel.outer       = (int)seqIdx;
                    m_inputSeqWin.sel.inner       = 0;
                    m_inputSeqWin.sel.scrollOuter = true;
                    m_inputSeqWin.open            = true;
                    m_inputSeqWin.pendingFocus    = true;
                }
            }
        }

        // extradata (uint32_t, navigate to cancel-extra)
        // TK8: extradata pointer is always valid (game crashes on null); minimum valid index = 0
        bool extValid = (c.extradata_idx != 0xFFFFFFFF) &&
                        (c.extradata_idx < (uint32_t)m_data.cancelExtraBlock.size());
        ImGui::PushStyleColor(ImGuiCol_Text, extValid ? kGreen : kPink);
        ImGui::TextUnformatted(CancelLabel::Extradata); ShowFieldTooltip(FieldTT::Cancel::Extradata);
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
        int extTmp = (c.extradata_idx == 0xFFFFFFFF) ? 0 : (int)c.extradata_idx;
        if (ImGui::InputInt("##ext_idx", &extTmp, 0, 0)) {
            c.extradata_idx = (extTmp < 0) ? 0 : (uint32_t)extTmp;
            m_dirty = true;
        }
        ImGui::SameLine();
        if (GoButton("##ext_go", extValid)) {
            m_cancelsWin.extradataSel       = (int)c.extradata_idx;
            m_cancelsWin.extraScrollPending = true;
        }

        // requirements (uint32_t, navigate to requirement window)
        bool reqValid = (c.req_list_idx != 0xFFFFFFFF) &&
                        (c.req_list_idx < (uint32_t)m_data.requirementBlock.size());
        ImGui::PushStyleColor(ImGuiCol_Text, reqValid ? kGreen : kPink);
        ImGui::TextUnformatted(CancelLabel::Requirements); ShowFieldTooltip(FieldTT::Cancel::Requirements);
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
        int reqTmp = (c.req_list_idx == 0xFFFFFFFF) ? -1 : (int)c.req_list_idx;
        if (ImGui::InputInt("##req_idx", &reqTmp, 0, 0)) {
            c.req_list_idx = (reqTmp < 0) ? 0xFFFFFFFF : (uint32_t)reqTmp;
            m_dirty = true;
        }
        ImGui::SameLine();
        if (GoButton("##req_go", reqValid)) {
            const auto& blk = m_data.requirementBlock;
            auto grps = ComputeGroups(blk, +[](const ParsedRequirement& rr)->bool{
                return rr.req == GameStatic::Get().data.reqListEnd; });
            int gi = FindGroupOuter(grps, c.req_list_idx);
            if (gi >= 0) { m_reqWinSel.outer = gi; m_reqWinSel.inner = 0; m_reqWinSel.scrollOuter = true; }
            m_reqWinOpen = true; m_reqWinFocus = true;
        }

        // move (uint16_t, navigate — same logic as before)
        const bool isTerm = ((c.command == 0x8000 || c.command == GameStatic::Get().data.groupCancelEnd)
                             && c.move_id == 0x8000);
        bool isGroupCancel  = c.command == GameStatic::Get().data.groupCancelStart;
        bool moveValid  = false;
        int  resolvedIdx = -1;
        const char* moveLbl = CancelLabel::Move;

        if (isGroupCancel) {
            moveLbl   = CancelLabel::GroupCancelIdx;
            moveValid = (FindGroupOuter(gcGroups, (uint32_t)c.move_id) >= 0);
        } else if (!isTerm && c.move_id >= 0x8000) {
            const uint32_t aliasIdx = c.move_id - 0x8000u;
            if (aliasIdx < m_data.originalAliases.size()) {
                const uint16_t res = m_data.originalAliases[aliasIdx];
                if ((size_t)res < m_data.moves.size()) { resolvedIdx = (int)res; moveValid = true; }
            }
        } else {
            moveValid = !isTerm && (c.move_id < (uint16_t)m_data.moves.size());
        }

        ImGui::PushStyleColor(ImGuiCol_Text, moveValid ? kGreen : kPink);
        ImGui::TextUnformatted(moveLbl);
        ShowFieldTooltip(isGroupCancel ? FieldTT::Cancel::GroupCancelIdx : FieldTT::Cancel::Move);
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
        int moveTmp = (int)(uint16_t)c.move_id;
        if (ImGui::InputInt("##mv_idx", &moveTmp, 0, 0)) {
            c.move_id = (uint16_t)(moveTmp < 0 ? 0 : moveTmp > 0xFFFF ? 0xFFFF : moveTmp);
            m_dirty = true;
            QueueLiveTouch(isGroupCancel ? LiveTouch::GroupCancel : LiveTouch::Cancel, blockIdx);
        }
        ImGui::SameLine();
        if (GoButton("##mv_go", moveValid)) {
            if (isGroupCancel) {
                int gi = FindGroupOuter(gcGroups, (uint32_t)c.move_id);
                if (gi >= 0) {
                    m_cancelsWin.groupCancelSel.outer       = gi;
                    m_cancelsWin.groupCancelSel.inner       = 0;
                    m_cancelsWin.groupCancelSel.scrollOuter = true;
                }
                m_cancelsWin.open = true; m_cancelsWin.pendingFocus = true;
            } else if (!isTerm && c.move_id >= 0x8000) {
                if (resolvedIdx >= 0) { m_selectedIdx = resolvedIdx; m_moveListScrollPending = true; }
            } else {
                m_selectedIdx = (int)c.move_id; m_moveListScrollPending = true;
            }
        }

        // Display Move name underneath the "move" field
        if (!isGroupCancel) {
            ImGui::Text("Move: %s", getMoveName(m_data, c.move_id).c_str());
        }
    }


    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::Spacing();

    // --- Block 2: input_window_start / end / starting_frame / option ---
    float fH2     = ImGui::GetFrameHeight() + sty.ItemSpacing.y;
    float block2H = fH2 * 4.0f - sty.ItemSpacing.y + sty.WindowPadding.y * 2.0f;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
    if (ImGui::BeginChild("##cdt_b2", ImVec2(-1.0f, block2H), ImGuiChildFlags_Borders))
    {
        constexpr ImGuiTableFlags kTF = ImGuiTableFlags_SizingFixedFit;
        if (ImGui::BeginTable("##cdt_tbl2", 2, kTF, ImVec2(-1.0f, 0.0f))) {
            ImGui::TableSetupColumn("##l2", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("##v2", ImGuiTableColumnFlags_WidthStretch);

            auto Row32 = [&](const char* id, const char* lbl, uint32_t& v, const FieldTooltip& tt = {}) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
                ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                int tmp = (int)v;
                if (ImGui::InputInt(id, &tmp, 0, 0)) { v = (uint32_t)tmp; m_dirty = true; }
            };
            auto Row16 = [&](const char* id, const char* lbl, uint16_t& v, const FieldTooltip& tt = {}) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
                ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                int tmp = (int)v;
                if (ImGui::InputInt(id, &tmp, 0, 0)) { v = (uint16_t)tmp; m_dirty = true; }
            };

            Row32("##fws", CancelLabel::InputWindowStart, c.frame_window_start, FieldTT::Cancel::InputWindowStart);
            Row32("##fwe", CancelLabel::InputWindowEnd,   c.frame_window_end,   FieldTT::Cancel::InputWindowEnd);
            Row32("##sf",  CancelLabel::StartingFrame,    c.starting_frame,     FieldTT::Cancel::StartingFrame);
            Row16("##opt", CancelLabel::Option,           c.cancel_option,      FieldTT::Cancel::Option);
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

// -------------------------------------------------------------
//  Cancel list helpers: make terminator/empty cancel entries
// -------------------------------------------------------------

static ParsedCancel MakeCancelTerminator()
{
    ParsedCancel c{};
    c.command       = 0x8000;
    c.move_id       = 0x8001;
    c.req_list_idx  = 0;
    c.extradata_idx = 0;  // TK8: always valid; index 0 = cancel_extra[0]
    c.group_cancel_list_idx = 0xFFFFFFFF;
    return c;
}

static ParsedCancel MakeGroupCancelTerminator()
{
    ParsedCancel c{};
    c.command       = (uint64_t)GameStatic::Get().data.groupCancelEnd;
    c.move_id       = 0x8000;
    c.req_list_idx  = 0xFFFFFFFF;
    c.extradata_idx = 0;  // TK8: always valid; index 0 = cancel_extra[0]
    c.group_cancel_list_idx = 0xFFFFFFFF;
    return c;
}

static ParsedCancel MakeEmptyCancel()
{
    ParsedCancel c{};
    c.command       = 0;
    c.move_id       = 0;
    c.req_list_idx  = 0xFFFFFFFF;
    c.extradata_idx = 0;  // TK8: always valid; index 0 = cancel_extra[0]
    c.group_cancel_list_idx = 0xFFFFFFFF;
    return c;
}

static void RenderCancelSection(
    const char* outerChildId, const char* innerChildId, const char* detailChildId,
    std::vector<ParsedCancel>& block,
    std::vector<std::pair<uint32_t,uint32_t>> groups,  // passed by value, recomputed inside
    MovesetEditorWindow::TwoLevelSel& sel,
    const char* listLabel,
    float sectionH,
    uint64_t terminatorCmd,
    MovesetEditorWindow* win,
    const std::vector<std::pair<uint32_t,uint32_t>>& gcGroups,
    MotbinData& data,
    bool& dirty,
    bool isGroupCancel,
    float& outerW, float& innerW)
{
    auto recompGroups = [&]() {
        if (isGroupCancel) {
            const uint64_t gcEnd = GameStatic::Get().data.groupCancelEnd;
            groups = ComputeGroups(block, [gcEnd](const ParsedCancel& c){ return c.command == gcEnd; });
        } else {
            groups = ComputeGroups(block, +[](const ParsedCancel& c){ return c.command == 0x8000; });
        }
    };

    // ---- Outer panel ----
    ImGui::BeginChild(outerChildId, ImVec2(outerW, sectionH), true);
    {
        const char* typeName = isGroupCancel ? "Group-Cancel-list" : "Cancel-list";
        ImGui::TextDisabled("%s (%d)", listLabel, (int)groups.size());        ImGui::Separator();

        ListAction outerAct = ListAction::None;

        ImGui::BeginChild((std::string(outerChildId) + "_sl").c_str(), ImVec2(0, 0), false);
        for (int gi = 0; gi < (int)groups.size(); ++gi) {
            uint32_t items = groups[gi].second;
            char lbl[48]; snprintf(lbl, sizeof(lbl), "#%u  %u items##g%d", groups[gi].first, items, gi);
            ImGui::PushID(gi);
            bool s = (sel.outer == gi);
            if (ImGui::Selectable(lbl, s)) { sel.outer = gi; sel.inner = 0; }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { sel.outer = gi; sel.inner = 0; }
            ListAction a = OuterListContextMenu(typeName);
            if (a != ListAction::None) outerAct = a;
            if (s && sel.scrollOuter) { ImGui::SetScrollHereY(0.5f); sel.scrollOuter = false; }
            ImGui::PopID();
        }
        { char bgId[64]; snprintf(bgId, sizeof(bgId), "%s_bg", outerChildId);
          ListAction a = OuterListBgMenu(bgId, typeName); if (a != ListAction::None) outerAct = a; }
        ImGui::EndChild();

        bool hasOuter = (sel.outer < (int)groups.size());
        if (outerAct == ListAction::Insert) {
            win->DisableLiveEditing();
            uint32_t insertPos = hasOuter
                ? groups[sel.outer].first + groups[sel.outer].second
                : (uint32_t)block.size();
            ParsedCancel term = isGroupCancel ? MakeGroupCancelTerminator() : MakeCancelTerminator();
            block.insert(block.begin() + insertPos, term);
            if (isGroupCancel) FixupRef_GroupCancel(data, insertPos, true);
            else               FixupRef_Cancel(data, insertPos, true);
            sel.outer = hasOuter ? sel.outer + 1 : 0; sel.inner = 0; dirty = true;
            recompGroups();
        } else if (outerAct == ListAction::Duplicate && hasOuter) {
            win->DisableLiveEditing();
            uint32_t gf = groups[sel.outer].first, gc = groups[sel.outer].second;
            for (uint32_t k = 0; k < gc; ++k) block.push_back(block[gf + k]);
            dirty = true; recompGroups();
        } else if (outerAct == ListAction::Remove && hasOuter) {
            uint32_t gf = groups[sel.outer].first, gc = groups[sel.outer].second;
            uint32_t refs = isGroupCancel ? CountRefs_GroupCancel(data, gf) : CountRefs_Cancel(data, gf);
            int co = sel.outer;
            auto doRem = [&block, &data, &dirty, &sel, isGroupCancel, gf, gc, co, win]() {
                for (int i = (int)gc - 1; i >= 0; --i) {
                    uint32_t pos = gf + (uint32_t)i;
                    if (isGroupCancel) FixupRef_GroupCancel(data, pos, false);
                    else               FixupRef_Cancel(data, pos, false);
                    block.erase(block.begin() + pos);
                }
                sel.outer = (std::max)(0, co - 1); sel.inner = 0; dirty = true;
                win->DisableLiveEditing();
            };
            if (refs > 0) {
                snprintf(win->m_removeConfirm.message, sizeof(win->m_removeConfirm.message),
                    "Cancel-list at index %u is referenced by %u location(s).\nRemove anyway?", gf, refs);
                win->m_removeConfirm.onConfirm = doRem; win->m_removeConfirm.callerViewportId = ImGui::GetWindowViewport()->ID; win->m_removeConfirm.pending = true;
            } else { doRem(); recompGroups(); }
        }
    }
    ImGui::EndChild();

    recompGroups();

    VSplitter("##can_isp1", &outerW, 100.0f, 240.0f);

    // ---- Inner panel ----
    ImGui::BeginChild(innerChildId, ImVec2(innerW, sectionH), true);
    {
        bool hasOuter = (sel.outer < (int)groups.size());

        int innerReal = hasOuter ? (int)groups[sel.outer].second - 1 : 0;
        ImGui::TextDisabled("%s (%d)", isGroupCancel ? "Group-Cancels" : "Cancels", innerReal < 0 ? 0 : innerReal);        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        ImGui::BeginChild((std::string(innerChildId) + "_sl").c_str(), ImVec2(0, 0), false);
        hasOuter = (sel.outer < (int)groups.size());
        if (hasOuter) {
            uint32_t start = groups[sel.outer].first;
            uint32_t count = groups[sel.outer].second;
            for (uint32_t k = 0; k < count; ++k) {
                uint32_t idx = start + k;
                if (idx >= (uint32_t)block.size()) break;
                const ParsedCancel& c = block[idx];
                bool isTerm = (c.command == terminatorCmd);
                char lbl[128];
                if (isTerm)
                    snprintf(lbl, sizeof(lbl), "#%u  [END]##ci%u", k, idx);
                else if (c.command == GameStatic::Get().data.groupCancelStart)
                    snprintf(lbl, sizeof(lbl), "#%u  [GRP_START]##ci%u", k, idx);
                else if (c.command == GameStatic::Get().data.groupCancelEnd)
                    snprintf(lbl, sizeof(lbl), "#%u  [GRP_END]##ci%u", k, idx);
                else {
                    std::string moveName = getMoveName(data, c.move_id);
                    snprintf(lbl, sizeof(lbl), "#%u  ->%s (%u)##ci%u", k, moveName.c_str(), c.move_id, idx);
                }
                ImGui::PushID((int)k);
                if (isTerm) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f,0.5f,0.5f,1.0f));
                bool s = (sel.inner == (int)k);
                if (ImGui::Selectable(lbl, s, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) sel.inner = (int)k;
                if (isTerm) ImGui::PopStyleColor();

                bool canUp   = !isTerm && k > 0;
                bool canDown = !isTerm && (int)k < (int)count - 2;
                bool canInsB = isTerm ? true : (k > 0);
                bool canInsA = !isTerm;
                RowResult rr = ListRow(isTerm, canUp, canDown, !isTerm, !isTerm, canInsB, canInsA, s);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = (int)k; pendInsAfter = rr.insertAfter; }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action ----
        if (pendAct != ListAction::None && hasOuter && pendK >= 0) {
            uint32_t gf = groups[sel.outer].first, gc = groups[sel.outer].second;
            auto fixupFn = isGroupCancel ? &FixupRef_GroupCancel : &FixupRef_Cancel;
            auto countFn = isGroupCancel ? &CountRefs_GroupCancel : &CountRefs_Cancel;
            if (ApplyRowAction2Level(win, data, dirty, sel.inner, block, gf, gc, pendAct, pendK, pendInsAfter,
                                     fixupFn, countFn, MakeEmptyCancel(), isGroupCancel ? "Group-Cancel" : "Cancel",
                                     isGroupCancel ? MovesetEditorWindow::LiveTouch::GroupCancel
                                                   : MovesetEditorWindow::LiveTouch::Cancel))
                recompGroups();
        }
    }
    ImGui::EndChild();

    VSplitter("##can_isp2", &innerW, 100.0f, 150.0f);
    ImGui::BeginChild(detailChildId, ImVec2(0.0f, sectionH), false);
    if (sel.outer < (int)groups.size()) {
        uint32_t start = groups[sel.outer].first;
        uint32_t idx = start + (uint32_t)sel.inner;
        if (idx < (uint32_t)block.size())
            win->RenderCancelInnerDetail(block[idx], sel.inner, idx, gcGroups);
    }
    ImGui::EndChild();
}

void MovesetEditorWindow::RenderSubWin_Cancels()
{
    if (!m_cancelsWin.open) return;
    // Bring-to-front: skip one frame so the window re-appears and ImGui auto-focuses it.
    if (m_cancelsWin.pendingFocus) { m_cancelsWin.pendingFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("Cancels", 960.0f, 600.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Cancels##blkwin").c_str(), &m_cancelsWin.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    const uint64_t gcEnd = GameStatic::Get().data.groupCancelEnd;
    auto isCancelTerm      = +[](const ParsedCancel& c)->bool { return c.command == 0x8000; };
    auto isGroupCancelTerm = [gcEnd](const ParsedCancel& c)->bool { return c.command == gcEnd; };
    auto cancelGroups      = ComputeGroups(m_data.cancelBlock,      isCancelTerm);
    auto groupCancelGroups = ComputeGroups(m_data.groupCancelBlock, isGroupCancelTerm);

    static constexpr float   kCexW   = 260.0f;
    static constexpr ImVec4  kBlockBg = {0.14f, 0.14f, 0.18f, 1.00f};
    static constexpr ImVec4  kSelBg   = {0.22f, 0.22f, 0.30f, 1.00f};
    static constexpr ImVec4  kTTCol   = {0.40f, 0.75f, 1.00f, 1.00f};
    static constexpr float   kTTH     = 20.0f;

    float& leftW = SectionW("can_left", 0.0f);
    if (leftW <= 0.0f) leftW = ImGui::GetContentRegionAvail().x - kCexW - ImGui::GetStyle().ItemSpacing.x;

    // Left: tab bar (Cancel List | Group Cancel List)
    ImGui::BeginChild("##canleft", ImVec2(leftW, 0.0f), false);
    {
        if (ImGui::BeginTabBar("##cantabs"))
        {
            const int pt = m_cancelsWin.pendingTab;
            m_cancelsWin.pendingTab = -1;
            ImGuiTabItemFlags f0 = (pt == 0) ? ImGuiTabItemFlags_SetSelected : 0;
            ImGuiTabItemFlags f1 = (pt == 1) ? ImGuiTabItemFlags_SetSelected : 0;

            if (ImGui::BeginTabItem("Cancel List", nullptr, f0))
            {
                RenderCancelSection("##co","##ci","##cd",
                    m_data.cancelBlock, cancelGroups, m_cancelsWin.cancelSel,
                    "Cancel Lists", 0.0f, 0x8000,
                    this, groupCancelGroups,
                    m_data, m_dirty, false,
                    SectionW("can_outer", 180.0f), SectionW("can_inner", 180.0f));
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Group Cancel List", nullptr, f1))
            {
                RenderCancelSection("##gco","##gci","##gcd",
                    m_data.groupCancelBlock, groupCancelGroups, m_cancelsWin.groupCancelSel,
                    "Group Cancel Lists", 0.0f, (uint64_t)GameStatic::Get().data.groupCancelEnd,
                    this, {},
                    m_data, m_dirty, true,
                    SectionW("gcan_outer", 180.0f), SectionW("gcan_inner", 180.0f));
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::EndChild();

    // Right: cancel-extra (card style, always visible)
    VSplitter("##can_sp", &leftW, 300.0f, 180.0f);
    ImGui::BeginChild("##cexcol", ImVec2(0.0f, 0.0f), true);
    {
        auto& cexBlk  = m_data.cancelExtraBlock;
        int   cexTotal = (int)cexBlk.size();

        // Header: "Cancel Extras (N)"
        ImGui::TextDisabled("Cancel Extras (%d)", cexTotal);        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        // Card-style items. Header row carries the action buttons, so use the button-row
        // height for it to keep each card tall enough (no per-card scrollbar).
        const ImGuiStyle& sty = ImGui::GetStyle();
        float cardH = ListRowHeight() + 2.0f + sty.ItemSpacing.y
                    + ImGui::GetFrameHeight() + sty.ItemSpacing.y
                    + kTTH + sty.WindowPadding.y * 2.0f;

        ImGui::BeginChild("##cex_scroll", ImVec2(0.0f, 0.0f), false);
        for (int i = 0; i < cexTotal; ++i)
        {
            bool sel = (m_cancelsWin.extradataSel == i);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, sel ? kSelBg : kBlockBg);
            char cardId[32]; snprintf(cardId, sizeof(cardId), "##cex_%d", i);
            if (ImGui::BeginChild(cardId, ImVec2(-1.0f, cardH), ImGuiChildFlags_Borders))
            {
                // Click anywhere in the card to select
                if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                    && ImGui::IsMouseClicked(0))
                    m_cancelsWin.extradataSel = i;

                ImGui::TextDisabled("#%d", i);
                RowResult rr = ListRowCard(i > 0, i < cexTotal - 1, true, true, true, true, sel);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = i; pendInsAfter = rr.insertAfter; }

                // "value" label + InputInt on same row (2-col table)
                constexpr ImGuiTableFlags kTF = ImGuiTableFlags_SizingFixedFit;
                if (ImGui::BeginTable("##cex_row", 2, kTF, ImVec2(-1.0f, 0.0f))) {
                    ImGui::TableSetupColumn("##cxl", ImGuiTableColumnFlags_WidthFixed);
                    ImGui::TableSetupColumn("##cxv", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("value");
                    ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                    char cxid[32]; snprintf(cxid, sizeof(cxid), "##cxv%d", i);
                    int cxtmp = (int)cexBlk[i];
                    if (ImGui::InputInt(cxid, &cxtmp, 0, 0)) { cexBlk[i] = (uint32_t)cxtmp; m_dirty = true; }
                    ImGui::EndTable();
                }

                // Cancel-extra description from MovesetDataDict
                {
                    static constexpr ImVec4 kGreen = { 0.30f, 0.88f, 0.42f, 1.00f };
                    static constexpr ImVec4 kRed   = { 0.90f, 0.30f, 0.30f, 1.00f };
                    const char* desc = MovesetDataDict::Get().GetCancelExtra(cexBlk[i]);
                    if (desc && desc[0] != '\0') {
                        ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
                        ImGui::TextUnformatted(desc);
                        ImGui::PopStyleColor();
                    } else {
                        ImGui::PushStyleColor(ImGuiCol_Text, kRed);
                        ImGui::TextUnformatted("Unknown");
                        ImGui::PopStyleColor();
                    }
                }
            }
            ImGui::EndChild();
            // 카드가 ##cex_scroll의 last item이 된 시점에서 스크롤 적용
            if (sel && m_cancelsWin.extraScrollPending) {
                ImGui::SetScrollHereY(0.5f);
                m_cancelsWin.extraScrollPending = false;
            }
            ImGui::PopStyleColor();
            ImGui::Spacing();
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action (flat, referenced via extradata_idx) ----
        if (pendAct != ListAction::None && pendK >= 0) {
            ApplyRowActionFlat(this, m_data, m_dirty, m_cancelsWin.extradataSel, cexBlk,
                               pendAct, pendK, pendInsAfter,
                               &FixupRef_CancelExtra, &CountRefs_CancelExtra, &SwapRefs_CancelExtra,
                               (uint32_t)0u, "Cancel-extra", LiveTouch::CancelExtra);
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

// -------------------------------------------------------------
//  Hit Conditions subwindow  (3-panel)
//  Outer groups: sequences ending with req==1100 terminator
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSubWin_HitConditions()
{
    if (!m_hitCondWinOpen) return;
    // Bring-to-front: skip one frame so the window re-appears and ImGui auto-focuses it.
    if (m_hitCondWinFocus) { m_hitCondWinFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("HitConditions", 650.0f, 400.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Hit Conditions##blkwin").c_str(), &m_hitCondWinOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    auto& blk = m_data.hitConditionBlock;
    const auto& reqBlk = m_data.requirementBlock;

    auto isHcEnd = [&](const ParsedHitCondition& h) -> bool {
        if (h.requirement_addr == 0) return true;
        if (h.req_list_idx != 0xFFFFFFFF && h.req_list_idx < (uint32_t)reqBlk.size())
            return (reqBlk[h.req_list_idx].req == GameStatic::Get().data.reqListEnd);
        return false;
    };
    auto mkGroups = [&]{ return ComputeGroups(blk, isHcEnd); };
    auto groups = mkGroups();
    float& outerW = SectionW("hc_outer", 180.0f);
    float& innerW = SectionW("hc_inner", 180.0f);

    // ---- Outer list ----
    ImGui::BeginChild("##hc_outer", ImVec2(outerW, 0.0f), true);
    {
        ImGui::TextDisabled("Hit Condition Lists (%d)", (int)groups.size());        ImGui::Separator();

        ListAction outerAct = ListAction::None;

        ImGui::BeginChild("##hc_outer_sl", ImVec2(0, 0), false);
        for (int gi = 0; gi < (int)groups.size(); ++gi) {
            uint32_t items = groups[gi].second;
            char lbl[48]; snprintf(lbl, sizeof(lbl), "#%u  %u items##hcg%d", groups[gi].first, items, gi);
            ImGui::PushID(gi);
            bool s = (m_hitCondWinSel.outer == gi);
            if (ImGui::Selectable(lbl, s)) { m_hitCondWinSel.outer = gi; m_hitCondWinSel.inner = 0; }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { m_hitCondWinSel.outer = gi; m_hitCondWinSel.inner = 0; }
            ListAction a = OuterListContextMenu("Hit-condition-list");
            if (a != ListAction::None) outerAct = a;
            if (s && m_hitCondWinSel.scrollOuter) { ImGui::SetScrollHereY(0.5f); m_hitCondWinSel.scrollOuter = false; }
            ImGui::PopID();
        }
        { ListAction a = OuterListBgMenu("##hc_outer_bg", "Hit-condition-list"); if (a != ListAction::None) outerAct = a; }
        ImGui::EndChild();

        bool hasOuter = (m_hitCondWinSel.outer < (int)groups.size());
        if (outerAct == ListAction::Insert) {
            DisableLiveEditing();
            uint32_t insertPos = hasOuter
                ? groups[m_hitCondWinSel.outer].first + groups[m_hitCondWinSel.outer].second
                : (uint32_t)blk.size();
            ParsedHitCondition term{};
            blk.insert(blk.begin() + insertPos, term);
            FixupRef_HitCond(m_data, insertPos, true);
            m_hitCondWinSel.outer = hasOuter ? m_hitCondWinSel.outer + 1 : 0;
            m_hitCondWinSel.inner = 0; m_dirty = true;
            groups = mkGroups();
        } else if (outerAct == ListAction::Duplicate && hasOuter) {
            DisableLiveEditing();
            uint32_t gf = groups[m_hitCondWinSel.outer].first, gc = groups[m_hitCondWinSel.outer].second;
            for (uint32_t k = 0; k < gc; ++k) blk.push_back(blk[gf + k]);
            m_dirty = true; groups = mkGroups();
        } else if (outerAct == ListAction::Remove && hasOuter) {
            uint32_t gf = groups[m_hitCondWinSel.outer].first, gc = groups[m_hitCondWinSel.outer].second;
            uint32_t refs = CountRefs_HitCond(m_data, gf);
            int co = m_hitCondWinSel.outer;
            auto doRem = [this, gf, gc, co]() {
                for (int i = (int)gc - 1; i >= 0; --i) {
                    uint32_t pos = gf + (uint32_t)i;
                    FixupRef_HitCond(m_data, pos, false);
                    m_data.hitConditionBlock.erase(m_data.hitConditionBlock.begin() + pos);
                }
                m_hitCondWinSel.outer = (std::max)(0, co - 1); m_hitCondWinSel.inner = 0; m_dirty = true;
                DisableLiveEditing();
            };
            if (refs > 0) {
                snprintf(m_removeConfirm.message, sizeof(m_removeConfirm.message),
                    "Hit-condition-list at index %u is referenced by %u location(s).\nRemove anyway?", gf, refs);
                m_removeConfirm.onConfirm = doRem; m_removeConfirm.callerViewportId = ImGui::GetWindowViewport()->ID; m_removeConfirm.pending = true;
            } else { doRem(); groups = mkGroups(); }
        }
    }
    ImGui::EndChild();
    VSplitter("##hc_sp1", &outerW, 90.0f, 260.0f);

    groups = mkGroups();

    // ---- Inner list ----
    ImGui::BeginChild("##hc_inner", ImVec2(innerW, 0.0f), true);
    {
        bool hasOuter = (m_hitCondWinSel.outer < (int)groups.size());

        int innerReal = hasOuter ? (int)groups[m_hitCondWinSel.outer].second - 1 : 0;
        ImGui::TextDisabled("Hit Conditions (%d)", innerReal < 0 ? 0 : innerReal);        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        ImGui::BeginChild("##hc_inner_sl", ImVec2(0, 0), false);
        hasOuter = (m_hitCondWinSel.outer < (int)groups.size());
        if (hasOuter) {
            uint32_t start = groups[m_hitCondWinSel.outer].first;
            uint32_t count = groups[m_hitCondWinSel.outer].second;
            for (uint32_t k = 0; k < count; ++k) {
                uint32_t idx = start + k;
                if (idx >= (uint32_t)blk.size()) break;
                const ParsedHitCondition& h = blk[idx];
                bool isTerm = isHcEnd(h);
                char lbl[48];
                if (isTerm) snprintf(lbl, sizeof(lbl), "#%u  [END] Default / Grounded##hci%u",   k, idx);
                else {
                    int req = m_data.requirementBlock[h.req_list_idx].req;
                    bool hasExtFlag = hasReq(m_data, h.req_list_idx, REQ_EXTENSION);
                    bool hasAirFlag = hasReq(m_data, h.req_list_idx, REQ_AIRBORNE);
                    bool isInHeat = hasReq(m_data, h.req_list_idx, REQ_IN_HEAT);
                    bool isHeatAvailable = hasReq(m_data, h.req_list_idx, REQ_HEAT_AVAIL);
                    std::string hcLabel = "";
                    if (isHeatAvailable) hcLabel = "Heat Engager";
                    else if (hasExtFlag) hcLabel = "Tornado";
                    else if (isInHeat) hcLabel = hasAirFlag ? "Airborne (Heat)" : "Grounded (Heat)";
                    else if (hasAirFlag) hcLabel = "Airborne";
                    else hcLabel = "req=" + std::to_string(req);

                    snprintf(lbl, sizeof(lbl), "#%u  %s##hci%u", k, hcLabel.c_str(), idx);
                }
                ImGui::PushID((int)k);
                if (isTerm) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f,0.5f,0.5f,1.0f));
                bool sel = (m_hitCondWinSel.inner == (int)k);
                if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) m_hitCondWinSel.inner = (int)k;
                if (isTerm) ImGui::PopStyleColor();

                bool canUp   = !isTerm && k > 0;
                bool canDown = !isTerm && (int)k < (int)count - 2;
                bool canInsB = isTerm ? true : (k > 0);
                bool canInsA = !isTerm;
                RowResult rr = ListRow(isTerm, canUp, canDown, !isTerm, !isTerm, canInsB, canInsA, sel);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = (int)k; pendInsAfter = rr.insertAfter; }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action ----
        if (pendAct != ListAction::None && hasOuter && pendK >= 0) {
            uint32_t gf = groups[m_hitCondWinSel.outer].first, gc = groups[m_hitCondWinSel.outer].second;
            ParsedHitCondition nh{}; nh.requirement_addr = 1;
            nh.req_list_idx = !reqBlk.empty() ? 0u : 0xFFFFFFFFu;
            if (ApplyRowAction2Level(this, m_data, m_dirty, m_hitCondWinSel.inner, blk, gf, gc,
                                     pendAct, pendK, pendInsAfter,
                                     &FixupRef_HitCond, &CountRefs_HitCond, nh, "Hit-condition",
                                     LiveTouch::HitCondition))
                groups = mkGroups();
        }
    }
    ImGui::EndChild();
    VSplitter("##hc_sp2", &innerW, 90.0f, 150.0f);

    groups = mkGroups();

    // ---- Detail ----
    ImGui::BeginChild("##hc_detail", ImVec2(0.0f, 0.0f), false);
    if (m_hitCondWinSel.outer < (int)groups.size())
    {
        uint32_t start = groups[m_hitCondWinSel.outer].first;
        uint32_t idx   = start + (uint32_t)m_hitCondWinSel.inner;
        if (idx < (uint32_t)blk.size())
        {
            ParsedHitCondition& h = m_data.hitConditionBlock[idx];
            const ImGuiStyle& sty = ImGui::GetStyle();
            static constexpr ImVec4 kBlockBg = {0.14f, 0.14f, 0.18f, 1.00f};
            static constexpr ImVec4 kGreen   = {0.55f, 0.85f, 0.55f, 1.0f};
            static constexpr ImVec4 kPink    = {1.00f, 0.50f, 0.65f, 1.0f};
            static constexpr ImVec4 kTTCol   = {0.40f, 0.75f, 1.00f, 1.00f};
            static constexpr float  kTTH     = 34.0f;

            // GoButton helper
            const float kArrowW = ImGui::GetFrameHeight() * 0.38f;
            const float kBtnW   = ImGui::CalcTextSize("Go ").x + kArrowW
                                + sty.FramePadding.x * 2.0f + 4.0f;
            auto GoButton = [&](const char* id, bool valid) -> bool {
                if (!valid) ImGui::BeginDisabled();
                const float  hh  = ImGui::GetFrameHeight();
                bool clicked     = ImGui::InvisibleButton(id, ImVec2(kBtnW, hh));
                const ImVec2 p0  = ImGui::GetItemRectMin();
                const ImVec2 p1  = ImGui::GetItemRectMax();
                const bool   hov = ImGui::IsItemHovered();
                const bool   act = ImGui::IsItemActive();
                ImDrawList*  dl  = ImGui::GetWindowDrawList();
                dl->AddRectFilled(p0, p1,
                    ImGui::GetColorU32(act ? ImGuiCol_ButtonActive : hov ? ImGuiCol_ButtonHovered : ImGuiCol_Button),
                    sty.FrameRounding);
                dl->AddRect(p0, p1, ImGui::GetColorU32(ImGuiCol_Border), sty.FrameRounding);
                const ImU32  col    = ImGui::GetColorU32(ImGuiCol_Text);
                const char*  txt    = "Go ";
                const ImVec2 txtSz  = ImGui::CalcTextSize(txt);
                const float  totalW = txtSz.x + kArrowW;
                const float  startX = p0.x + (kBtnW - totalW) * 0.5f;
                const float  midY   = (p0.y + p1.y) * 0.5f;
                const float  arrowH = hh * 0.30f;
                dl->AddText(ImVec2(startX, midY - txtSz.y * 0.5f), col, txt);
                dl->AddTriangleFilled(
                    ImVec2(startX + txtSz.x,           midY - arrowH * 0.5f),
                    ImVec2(startX + txtSz.x,           midY + arrowH * 0.5f),
                    ImVec2(startX + txtSz.x + kArrowW, midY), col);
                if (!valid) ImGui::EndDisabled();
                return clicked && valid;
            };

            // --- Block 1: requirements ---
            // Height: TextLineH + FrameH + kTTH + spacing×2 + padding×2
            float b1H = ImGui::GetTextLineHeight() + ImGui::GetFrameHeight() + kTTH
                      + sty.ItemSpacing.y * 2.0f + sty.WindowPadding.y * 2.0f;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
            if (ImGui::BeginChild("##hcdt_b1", ImVec2(-1.0f, b1H), ImGuiChildFlags_Borders))
            {
                bool reqValid = (h.req_list_idx != 0xFFFFFFFF) &&
                                (h.req_list_idx < (uint32_t)m_data.requirementBlock.size());
                ImGui::PushStyleColor(ImGuiCol_Text, reqValid ? kGreen : kPink);
                ImGui::TextUnformatted(HitCondLabel::Requirements); ShowFieldTooltip(FieldTT::HitCond::Requirements);
                ImGui::PopStyleColor();
                ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
                int reqTmp = (h.req_list_idx == 0xFFFFFFFF) ? -1 : (int)h.req_list_idx;
                if (ImGui::InputInt("##hcreq_val", &reqTmp, 0, 0)) {
                    h.req_list_idx = (reqTmp < 0) ? 0xFFFFFFFF : (uint32_t)reqTmp;
                    m_dirty = true;
                }
                ImGui::SameLine();
                if (GoButton("##hcreq_go", reqValid)) {
                    const auto& rblk = m_data.requirementBlock;
                    auto grps = ComputeGroups(rblk, +[](const ParsedRequirement& rr)->bool{
                        return rr.req == GameStatic::Get().data.reqListEnd; });
                    int gi = FindGroupOuter(grps, h.req_list_idx);
                    if (gi >= 0) { m_reqWinSel.outer = gi; m_reqWinSel.inner = 0; m_reqWinSel.scrollOuter = true; }
                    m_reqWinOpen = true; m_reqWinFocus = true; m_reqWinFocus = true;
                }
                // Tooltip area inside card
                ImGui::TextColored(kTTCol, " ");
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();

            ImGui::Spacing();

            // --- Block 2: damage / _0x0C / reaction_list ---
            // Height: FrameH×3 + TextLineH + spacing×3 + padding×2
            float b2H = ImGui::GetFrameHeight() * 3.0f + ImGui::GetTextLineHeight()
                      + sty.ItemSpacing.y * 3.0f + sty.WindowPadding.y * 2.0f;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
            if (ImGui::BeginChild("##hcdt_b2", ImVec2(-1.0f, b2H), ImGuiChildFlags_Borders))
            {
                // damage + _0x0C as 2-col label/input rows
                constexpr ImGuiTableFlags kTF = ImGuiTableFlags_SizingFixedFit;
                if (ImGui::BeginTable("##hcdt_tbl", 2, kTF, ImVec2(-1.0f, 0.0f))) {
                    ImGui::TableSetupColumn("##hl", ImGuiTableColumnFlags_WidthFixed);
                    ImGui::TableSetupColumn("##hv", ImGuiTableColumnFlags_WidthStretch);

                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", HitCondLabel::Damage); ShowFieldTooltip(FieldTT::HitCond::Damage);
                    ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                    { int tmp = (int)h.damage; if (ImGui::InputInt("##hc_dmg", &tmp, 0, 0)) { h.damage = (uint32_t)tmp; m_dirty = true; QueueLiveTouch(LiveTouch::HitCondition, idx); } }

                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", HitCondLabel::F0x0C); ShowFieldTooltip(FieldTT::HitCond::F0x0C);
                    ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                    { int tmp = (int)h._0x0C; if (ImGui::InputInt("##hc_f0c", &tmp, 0, 0)) { h._0x0C = (uint32_t)tmp; m_dirty = true; QueueLiveTouch(LiveTouch::HitCondition, idx); } }

                    ImGui::EndTable();
                }

                // reaction_list: label on top + input+Go below
                bool rlValid = (h.reaction_list_idx != 0xFFFFFFFF) &&
                               (h.reaction_list_idx < (uint32_t)m_data.reactionListBlock.size());
                ImGui::PushStyleColor(ImGuiCol_Text, rlValid ? kGreen : kPink);
                ImGui::TextUnformatted(HitCondLabel::ReactionList); ShowFieldTooltip(FieldTT::HitCond::ReactionList);
                ImGui::PopStyleColor();
                ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
                int rlTmp = (h.reaction_list_idx == 0xFFFFFFFF) ? -1 : (int)h.reaction_list_idx;
                if (ImGui::InputInt("##hcrl_val", &rlTmp, 0, 0)) {
                    h.reaction_list_idx = (rlTmp < 0) ? 0xFFFFFFFF : (uint32_t)rlTmp;
                    m_dirty = true;
                }
                ImGui::SameLine();
                if (GoButton("##hcrl_go", rlValid)) {
                    m_reacWin.open          = true;
                    m_reacWin.pendingFocus  = true;
                    m_reacWin.selectedIdx   = (int)h.reaction_list_idx;
                    m_reacWin.scrollPending = true;
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();

            // Plain tooltip space at bottom (no box)
            ImGui::Spacing();
            ImGui::TextColored(kTTCol, " ");
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

// -------------------------------------------------------------
//  ReactionLists subwindow  (master + 3-column detail)
//  (unchanged from before -- no 2-level needed, each entry is standalone)
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSubWin_ReactionLists()
{
    if (!m_reacWin.open) return;
    // Bring-to-front: skip one frame so the window re-appears and ImGui auto-focuses it.
    if (m_reacWin.pendingFocus) { m_reacWin.pendingFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("Reactions", 700.0f, 480.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Reaction Lists##blkwin").c_str(), &m_reacWin.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    auto& block = m_data.reactionListBlock;
    int total = (int)block.size();

    float& masterW = SectionW("rl_master", 190.0f);
    ImGui::BeginChild("##rl_master", ImVec2(masterW, 0.0f), true);
    {
        ImGui::TextDisabled("Reaction Lists (%d)", total);        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        ImGui::BeginChild("##rl_master_sl", ImVec2(0, 0), false);
        for (int i = 0; i < total; ++i)
        {
            char lbl[24]; snprintf(lbl, sizeof(lbl), "#%d", i);
            ImGui::PushID(i);
            bool sel = (m_reacWin.selectedIdx == i);
            if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) m_reacWin.selectedIdx = i;
            if (sel && m_reacWin.scrollPending) {
                ImGui::SetScrollHereY(0.5f);
                m_reacWin.scrollPending = false;
            }
            RowResult rr = ListRow(false, i > 0, i < total - 1, true, true, true, true, sel, /*insertOnly*/true);
            if (rr.act != ListAction::None) { pendAct = rr.act; pendK = i; pendInsAfter = rr.insertAfter; }
            ImGui::PopID();
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action (flat, referenced via pushback_idx) ----
        if (pendAct != ListAction::None && pendK >= 0) {
            ParsedReactionList nr{};
            for (int p = 0; p < 7; ++p) nr.pushback_idx[p] = 0xFFFFFFFF;
            ApplyRowActionFlat(this, m_data, m_dirty, m_reacWin.selectedIdx, block,
                               pendAct, pendK, pendInsAfter,
                               &FixupRef_ReactionList, &CountRefs_ReactionList, &SwapRefs_ReactionList,
                               nr, "Reaction-list", LiveTouch::Reaction);
            total = (int)block.size();
        }
    }
    ImGui::EndChild();

    VSplitter("##rl_sp", &masterW, 90.0f, 260.0f);
    ImGui::BeginChild("##rl_detail", ImVec2(0.0f, 0.0f), false);
    if (m_reacWin.selectedIdx >= 0 && m_reacWin.selectedIdx < total)
    {
        ParsedReactionList& rlm = m_data.reactionListBlock[m_reacWin.selectedIdx];
        ImGui::TextDisabled("ReactionList #%d", m_reacWin.selectedIdx);
        ImGui::Separator();

        float thirdW = ImGui::GetContentRegionAvail().x / 3.0f - ImGui::GetStyle().ItemSpacing.x;

        ImGui::BeginChild("##rl_mv", ImVec2(thirdW, 0.0f), true);
        ImGui::TextDisabled("reaction moves"); ImGui::Separator();
        if (BeginPropTable("##rlm", false, 120.0f)) {
            auto RlMoveEdit = [&](const char* inputId, const char* lbl, uint16_t& v) {
                bool gen = (v >= 0x8000);
                int res = -1;
                if (gen) { 
                    uint32_t ai = v-0x8000u;
                    if (ai<m_data.originalAliases.size()) {
                        uint16_t rv=m_data.originalAliases[ai]; 
                        if ((size_t)rv<m_data.moves.size()) res=(int)rv;
                    }
                }
                bool valid = gen ? (res>=0) : (v < (uint16_t)m_data.moves.size());
                auto r = RowMoveEditLink(inputId, lbl, v, valid, res, gen);
                if (r.changed) m_dirty = true;
                if (r.navigate) { m_selectedIdx = gen ? res : (int)v; m_moveListScrollPending = true; }

                std::string moveName = getMoveName(m_data, (int)(uint32_t)v);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
                ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + ImGui::GetContentRegionAvail().x);
                ImGui::Text("Move: %s", moveName.c_str());
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();          
            };
            RlMoveEdit("##rl_standing",         ReactionLabel::Standing,        rlm.standing);
            RlMoveEdit("##rl_ch",               ReactionLabel::Ch,              rlm.ch);
            RlMoveEdit("##rl_crouch",           ReactionLabel::Crouch,          rlm.crouch);
            RlMoveEdit("##rl_crouch_ch",        ReactionLabel::CrouchCh,        rlm.crouch_ch);
            RlMoveEdit("##rl_left_side",        ReactionLabel::LeftSide,        rlm.left_side);
            RlMoveEdit("##rl_left_side_crouch", ReactionLabel::LeftSideCrouch,  rlm.left_side_crouch);
            RlMoveEdit("##rl_right_side",       ReactionLabel::RightSide,       rlm.right_side);
            RlMoveEdit("##rl_right_side_crouch",ReactionLabel::RightSideCrouch, rlm.right_side_crouch);
            RlMoveEdit("##rl_back",             ReactionLabel::Back,            rlm.back);
            RlMoveEdit("##rl_back_crouch",      ReactionLabel::BackCrouch,   rlm.back_crouch);
            RlMoveEdit("##rl_block",            ReactionLabel::Block,        rlm.block);
            RlMoveEdit("##rl_crouch_block",     ReactionLabel::CrouchBlock,  rlm.crouch_block);
            RlMoveEdit("##rl_wallslump",        ReactionLabel::Wallslump,    rlm.wallslump);
            RlMoveEdit("##rl_downed",           ReactionLabel::Downed,       rlm.downed);
            ImGui::EndTable();
        }
        ImGui::EndChild(); ImGui::SameLine();

        static const char* kPbN[7] = {
            ReactionLabel::FrontPushback,
            ReactionLabel::BackturnedPushback,
            ReactionLabel::LeftSidePushback,
            ReactionLabel::RightSidePushback,
            ReactionLabel::FrontCounterhitPushback,
            ReactionLabel::DownedPushback,
            ReactionLabel::BlockPushback
        };
        ImGui::BeginChild("##rl_pb", ImVec2(thirdW, 0.0f), true);
        ImGui::TextDisabled("Pushbacks"); ImGui::Separator();
        if (BeginPropTable("##rlp")) {
            for (int p = 0; p < 7; ++p) {
                bool valid = (rlm.pushback_idx[p] != 0xFFFFFFFF) && (rlm.pushback_idx[p] < (uint32_t)m_data.pushbackBlock.size());
                char inputId[32]; snprintf(inputId, sizeof(inputId), "##rl_pb%d", p);
                auto r = RowIdxEditLink(inputId, kPbN[p], rlm.pushback_idx[p], valid);
                if (r.changed) m_dirty = true;
                if (r.navigate) { m_pushbackWin.open = true; m_pushbackWin.pendingFocus = true; m_pushbackWin.pushbackSel = (int)rlm.pushback_idx[p]; m_pushbackWin.pbScrollPending = true; }
            }
            ImGui::EndTable();
        }
        ImGui::EndChild(); ImGui::SameLine();

        ImGui::BeginChild("##rl_oth", ImVec2(0.0f, 0.0f), true);
        ImGui::TextDisabled("others"); ImGui::Separator();
        {
            if (BeginPropTable("##rlo")) {
                if (RowU16Edit("##rl_fd",  ReactionLabel::FrontDirection,           rlm.front_direction,      FieldTT::Reaction::FrontDirection))           { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_bd",  ReactionLabel::BackDirection,            rlm.back_direction,       FieldTT::Reaction::BackDirection))            { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_lsd", ReactionLabel::LeftSideDirection,        rlm.left_side_direction,  FieldTT::Reaction::LeftSideDirection))        { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_rsd", ReactionLabel::RightSideDirection,       rlm.right_side_direction, FieldTT::Reaction::RightSideDirection))       { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_fcd", ReactionLabel::FrontCounterhitDirection, rlm.front_ch_direction,   FieldTT::Reaction::FrontCounterhitDirection)) { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_dd",  ReactionLabel::DownedDirection,          rlm.downed_direction,     FieldTT::Reaction::DownedDirection))          { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_fr",  ReactionLabel::FrontRotation,            rlm.front_rotation,       FieldTT::Reaction::FrontRotation))            { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_br",  ReactionLabel::BackRotation,             rlm.back_rotation,        FieldTT::Reaction::BackRotation))             { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_lsr", ReactionLabel::LeftSideRotation,         rlm.left_side_rotation,   FieldTT::Reaction::LeftSideRotation))         { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_rsr", ReactionLabel::RightSideRotation,        rlm.right_side_rotation,  FieldTT::Reaction::RightSideRotation))        { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_vp",  ReactionLabel::VerticalPushback,         rlm.vertical_pushback,    FieldTT::Reaction::VerticalPushback))          { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                if (RowU16Edit("##rl_dr",  ReactionLabel::DownedRotation,           rlm.downed_rotation,      FieldTT::Reaction::DownedRotation))           { m_dirty = true; QueueLiveTouch(LiveTouch::Reaction, (uint32_t)m_reacWin.selectedIdx); }
                ImGui::EndTable();
            }
        }
        ImGui::EndChild();
    }
    ImGui::EndChild();
    ImGui::End();
}

// -------------------------------------------------------------
//  Pushbacks subwindow  (master list + detail + pushback-extra column)
//  (no 2-level needed -- each pushback entry is standalone)
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSubWin_Pushbacks()
{
    if (!m_pushbackWin.open) return;
    // Bring-to-front: skip one frame so the window re-appears and ImGui auto-focuses it.
    if (m_pushbackWin.pendingFocus) { m_pushbackWin.pendingFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("Pushbacks", 580.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Pushbacks##blkwin").c_str(), &m_pushbackWin.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    auto& pb = m_data.pushbackBlock;
    auto& pe = m_data.pushbackExtraBlock;
    float& leftW = SectionW("pb_left", 0.0f);
    if (leftW <= 0.0f) leftW = ImGui::GetContentRegionAvail().x - 240.0f - ImGui::GetStyle().ItemSpacing.x;

    ImGui::BeginChild("##pb_lm", ImVec2(leftW, 0.0f), false);
    {
        ImGui::BeginChild("##pblist", ImVec2(190.0f, 0.0f), true);
        {
            int pbTotal = (int)pb.size();
            ImGui::TextDisabled("Pushbacks (%d)", pbTotal);            ImGui::Separator();

            ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

            ImGui::BeginChild("##pblist_sl", ImVec2(0, 0), false);
            for (int i = 0; i < (int)pb.size(); ++i) {
                char lbl[24]; snprintf(lbl, sizeof(lbl), "#%d", i);
                ImGui::PushID(i);
                bool sel = (m_pushbackWin.pushbackSel == i);
                if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) m_pushbackWin.pushbackSel = i;
                if (sel && m_pushbackWin.pbScrollPending) {
                    ImGui::SetScrollHereY(0.5f);
                    m_pushbackWin.pbScrollPending = false;
                }
                RowResult rr = ListRow(false, i > 0, i < (int)pb.size() - 1, true, true, true, true, sel, /*insertOnly*/true);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = i; pendInsAfter = rr.insertAfter; }
                ImGui::PopID();
            }
            ImGui::EndChild();

            // ---- Apply the deferred row action (flat, referenced via pushback_idx) ----
            if (pendAct != ListAction::None && pendK >= 0) {
                ParsedPushback np{}; np.pushback_extra_idx = 0xFFFFFFFF;
                ApplyRowActionFlat(this, m_data, m_dirty, m_pushbackWin.pushbackSel, pb,
                                   pendAct, pendK, pendInsAfter,
                                   &FixupRef_Pushback, &CountRefs_Pushback, &SwapRefs_Pushback,
                                   np, "Pushback", LiveTouch::Pushback);
            }
        }
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginChild("##pbdetail", ImVec2(0.0f, 0.0f), false);
        if (m_pushbackWin.pushbackSel >= 0 && m_pushbackWin.pushbackSel < (int)pb.size()) {
            ParsedPushback& p = m_data.pushbackBlock[m_pushbackWin.pushbackSel];
            ImGui::TextDisabled("Pushback #%d", m_pushbackWin.pushbackSel); ImGui::Separator();
            if (BeginPropTable("##pbdt")) {
                if (RowU16Edit("##pb_val1", PushbackLabel::LinearDuration,     p.val1, FieldTT::Pushback::LinearDuration))     { m_dirty = true; QueueLiveTouch(LiveTouch::Pushback, (uint32_t)m_pushbackWin.pushbackSel); }
                if (RowU16Edit("##pb_val2", PushbackLabel::LinearDisplacement, p.val2, FieldTT::Pushback::LinearDisplacement)) { m_dirty = true; QueueLiveTouch(LiveTouch::Pushback, (uint32_t)m_pushbackWin.pushbackSel); }
                if (RowU32Edit("##pb_val3", PushbackLabel::NumOfExtraPushbacks,   p.val3, FieldTT::Pushback::NumOfExtraPushbacks))   { m_dirty = true; QueueLiveTouch(LiveTouch::Pushback, (uint32_t)m_pushbackWin.pushbackSel); }
                {
                    bool valid = (p.pushback_extra_idx != 0xFFFFFFFF) && (p.pushback_extra_idx < (uint32_t)pe.size());
                    auto r = RowIdxEditLink("##pb_extra_idx", PushbackLabel::PushbackExtradata, p.pushback_extra_idx, valid);
                    if (r.changed) m_dirty = true;
                    if (r.navigate) { m_pushbackWin.extraSel = (int)p.pushback_extra_idx; m_pushbackWin.extraScrollPending = true; }
                }
                ImGui::EndTable();
            }
        }
        ImGui::EndChild();
    }
    ImGui::EndChild();

    VSplitter("##pb_sp", &leftW, 200.0f, 160.0f);
    ImGui::BeginChild("##pecol", ImVec2(0.0f, 0.0f), true);
    {
        ImGui::TextDisabled("Pushback Extras (%d)", (int)pe.size());        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        static constexpr ImVec4 kBlockBg = {0.14f, 0.14f, 0.18f, 1.00f};
        static constexpr ImVec4 kSelBg   = {0.22f, 0.22f, 0.30f, 1.00f};
        const ImGuiStyle& psty = ImGui::GetStyle();
        // Header row carries the action buttons (taller than a text line), so size the card to
        // the button-row height to avoid a per-card scrollbar.
        float peCardH = ListRowHeight() + 2.0f + psty.ItemSpacing.y
                      + ImGui::GetFrameHeight() + psty.WindowPadding.y * 2.0f;

        ImGui::BeginChild("##pe_scroll", ImVec2(0.0f, 0.0f), false);
        for (int i = 0; i < (int)pe.size(); ++i) {
            bool sel = (m_pushbackWin.extraSel == i);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, sel ? kSelBg : kBlockBg);
            char cardId[32]; snprintf(cardId, sizeof(cardId), "##pe_%d", i);
            if (ImGui::BeginChild(cardId, ImVec2(-1.0f, peCardH), ImGuiChildFlags_Borders)) {
                if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseClicked(0))
                    m_pushbackWin.extraSel = i;
                ImGui::TextDisabled("#%d", i);
                RowResult rr = ListRowCard(i > 0, i < (int)pe.size() - 1, true, true, true, true, sel);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = i; pendInsAfter = rr.insertAfter; }

                ImGui::SetNextItemWidth(-1.0f);
                char peid[32]; snprintf(peid, sizeof(peid), "##pev%d", i);
                int petmp = (int)static_cast<int16_t>(m_data.pushbackExtraBlock[i].value);
                if (ImGui::InputInt(peid, &petmp, 0, 0)) { m_data.pushbackExtraBlock[i].value = static_cast<uint16_t>(static_cast<int16_t>(petmp)); m_dirty = true; }
            }
            ImGui::EndChild();
            if (sel && m_pushbackWin.extraScrollPending) { ImGui::SetScrollHereY(0.5f); m_pushbackWin.extraScrollPending = false; }
            ImGui::PopStyleColor();
            ImGui::Spacing();
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action (flat, referenced via pushback_extra_idx) ----
        if (pendAct != ListAction::None && pendK >= 0) {
            ApplyRowActionFlat(this, m_data, m_dirty, m_pushbackWin.extraSel, pe,
                               pendAct, pendK, pendInsAfter,
                               &FixupRef_PushbackExtra, &CountRefs_PushbackExtra, &SwapRefs_PushbackExtra,
                               ParsedPushbackExtra{}, "Pushback-extra", LiveTouch::PushbackExtra);
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

// -------------------------------------------------------------
//  Voiceclips subwindow
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSubWin_Voiceclips()
{
    if (!m_voiceclipWinOpen) return;
    // Bring-to-front: skip one frame so the window re-appears and ImGui auto-focuses it.
    if (m_voiceclipWinFocus) { m_voiceclipWinFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("Voiceclips", 640.0f, 380.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Voiceclips##blkwin").c_str(), &m_voiceclipWinOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    auto& blk = m_data.voiceclipBlock;
    auto vcIsEnd = +[](const ParsedVoiceclip& v)->bool{
        return v.val1 == 0xFFFFFFFFu && v.val2 == 0xFFFFFFFFu && v.val3 == 0xFFFFFFFFu; };
    auto mkGroups = [&]{ return ComputeGroups(blk, vcIsEnd); };
    auto groups = mkGroups();
    float& outerW = SectionW("vc_outer", 170.0f);
    float& innerW = SectionW("vc_inner", 170.0f);

    // ---- Outer list (voiceclip groups) ----
    ImGui::BeginChild("##vc_outer", ImVec2(outerW, 0.0f), true);
    {
        ImGui::TextDisabled("Voiceclip Lists (%d)", (int)groups.size());        ImGui::Separator();

        ListAction outerAct = ListAction::None;

        ImGui::BeginChild("##vc_outer_sl", ImVec2(0, 0), false);
        for (int gi = 0; gi < (int)groups.size(); ++gi) {
            uint32_t items = groups[gi].second;   // includes [END]
            char lbl[48]; snprintf(lbl, sizeof(lbl), "#%u  %u items##vg%d", groups[gi].first, items, gi);
            ImGui::PushID(gi);
            bool s = (m_voiceclipSel.outer == gi);
            if (ImGui::Selectable(lbl, s)) { m_voiceclipSel.outer = gi; m_voiceclipSel.inner = 0; }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { m_voiceclipSel.outer = gi; m_voiceclipSel.inner = 0; }
            ListAction a = OuterListContextMenu("Voiceclip-list");
            if (a != ListAction::None) outerAct = a;
            if (s && m_voiceclipSel.scrollOuter) { ImGui::SetScrollHereY(0.5f); m_voiceclipSel.scrollOuter = false; }
            ImGui::PopID();
        }
        { ListAction a = OuterListBgMenu("##vc_outer_bg", "Voiceclip-list"); if (a != ListAction::None) outerAct = a; }
        ImGui::EndChild();

        bool hasOuter = (m_voiceclipSel.outer < (int)groups.size());
        if (outerAct == ListAction::Insert) {
            DisableLiveEditing();
            uint32_t insertPos = hasOuter
                ? groups[m_voiceclipSel.outer].first + groups[m_voiceclipSel.outer].second
                : (uint32_t)blk.size();
            ParsedVoiceclip term{}; term.val1 = term.val2 = term.val3 = 0xFFFFFFFFu;
            blk.insert(blk.begin() + insertPos, term);
            FixupRef_Voiceclip(m_data, insertPos, true);
            m_voiceclipSel.outer = hasOuter ? m_voiceclipSel.outer + 1 : 0;
            m_voiceclipSel.inner = 0; m_dirty = true;
            groups = mkGroups();
        } else if (outerAct == ListAction::Duplicate && hasOuter) {
            DisableLiveEditing();
            uint32_t gf = groups[m_voiceclipSel.outer].first, gc = groups[m_voiceclipSel.outer].second;
            for (uint32_t k = 0; k < gc; ++k) blk.push_back(blk[gf + k]);
            m_dirty = true; groups = mkGroups();
        } else if (outerAct == ListAction::Remove && hasOuter) {
            uint32_t gf = groups[m_voiceclipSel.outer].first, gc = groups[m_voiceclipSel.outer].second;
            uint32_t refs = CountRefs_Voiceclip(m_data, gf);
            int co = m_voiceclipSel.outer;
            auto doRem = [this, gf, gc, co]() {
                for (int i = (int)gc - 1; i >= 0; --i) {
                    uint32_t pos = gf + (uint32_t)i;
                    FixupRef_Voiceclip(m_data, pos, false);
                    m_data.voiceclipBlock.erase(m_data.voiceclipBlock.begin() + pos);
                }
                m_voiceclipSel.outer = (std::max)(0, co - 1); m_voiceclipSel.inner = 0; m_dirty = true;
                DisableLiveEditing();
            };
            if (refs > 0) {
                snprintf(m_removeConfirm.message, sizeof(m_removeConfirm.message),
                    "Voiceclip-list at index %u is referenced by %u location(s).\nRemove anyway?", gf, refs);
                m_removeConfirm.onConfirm = doRem; m_removeConfirm.callerViewportId = ImGui::GetWindowViewport()->ID; m_removeConfirm.pending = true;
            } else { doRem(); groups = mkGroups(); }
        }
    }
    ImGui::EndChild();
    VSplitter("##vc_sp1", &outerW, 90.0f, 250.0f);

    groups = mkGroups();

    // ---- Inner list (items within the selected group) ----
    ImGui::BeginChild("##vc_inner", ImVec2(innerW, 0.0f), true);
    {
        bool hasOuter = (m_voiceclipSel.outer < (int)groups.size());
        int innerReal = hasOuter ? (int)groups[m_voiceclipSel.outer].second - 1 : 0; // exclude [END]
        ImGui::TextDisabled("Voiceclips (%d)", innerReal < 0 ? 0 : innerReal);        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        ImGui::BeginChild("##vc_inner_sl", ImVec2(0, 0), false);
        hasOuter = (m_voiceclipSel.outer < (int)groups.size());
        if (hasOuter) {
            uint32_t start = groups[m_voiceclipSel.outer].first;
            uint32_t count = groups[m_voiceclipSel.outer].second;   // includes [END]
            for (uint32_t k = 0; k < count; ++k) {
                uint32_t idx = start + k;
                if (idx >= (uint32_t)blk.size()) break;
                const ParsedVoiceclip& v = blk[idx];
                bool isTerm = vcIsEnd(v);
                char lbl[48];
                if (isTerm) snprintf(lbl, sizeof(lbl), "#%u  [END]##vci%u", k, idx);
                else        snprintf(lbl, sizeof(lbl), "#%u##vci%u", k, idx);
                ImGui::PushID((int)k);
                if (isTerm) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f,0.5f,0.5f,1.0f));
                bool sel = (m_voiceclipSel.inner == (int)k);
                if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) m_voiceclipSel.inner = (int)k;
                if (isTerm) ImGui::PopStyleColor();

                bool canUp   = !isTerm && k > 0;
                bool canDown = !isTerm && (int)k < (int)count - 2;
                bool canInsB = isTerm ? true : (k > 0);
                bool canInsA = !isTerm;
                RowResult rr = ListRow(isTerm, canUp, canDown, !isTerm, !isTerm, canInsB, canInsA, sel);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = (int)k; pendInsAfter = rr.insertAfter; }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action ----
        if (pendAct != ListAction::None && hasOuter && pendK >= 0) {
            uint32_t gf = groups[m_voiceclipSel.outer].first, gc = groups[m_voiceclipSel.outer].second;
            ParsedVoiceclip nv{}; nv.val1 = nv.val2 = nv.val3 = 0;
            if (ApplyRowAction2Level(this, m_data, m_dirty, m_voiceclipSel.inner, blk, gf, gc,
                                     pendAct, pendK, pendInsAfter,
                                     &FixupRef_Voiceclip, &CountRefs_Voiceclip, nv, "Voiceclip",
                                     LiveTouch::Voiceclip))
                groups = mkGroups();
        }
    }
    ImGui::EndChild();
    VSplitter("##vc_sp2", &innerW, 90.0f, 140.0f);

    groups = mkGroups();

    // ---- Detail ----
    ImGui::BeginChild("##vc_detail", ImVec2(0.0f, 0.0f), false);
    if (m_voiceclipSel.outer < (int)groups.size()) {
        uint32_t start = groups[m_voiceclipSel.outer].first;
        uint32_t idx = start + (uint32_t)m_voiceclipSel.inner;
        if (idx < (uint32_t)blk.size()) {
            ParsedVoiceclip& vc = blk[idx];
            const bool isEnd = vcIsEnd(vc);
            ImGui::TextDisabled("Voiceclip #%u%s", idx, isEnd ? "  [END]" : ""); ImGui::Separator();
            if (BeginPropTable("##vcdt")) {
                // tk_voiceclip fields are 'int' (signed) -- display as signed int32
                { int32_t tmp = static_cast<int32_t>(vc.val1);
                  if (RowI32Edit("##vc_val1", VoiceclipLabel::Folder, tmp, FieldTT::Voiceclip::Folder)) { vc.val1 = static_cast<uint32_t>(tmp); m_dirty = true; QueueLiveTouch(LiveTouch::Voiceclip, idx); } }
                { int32_t tmp = static_cast<int32_t>(vc.val2);
                  if (RowI32Edit("##vc_val2", VoiceclipLabel::Val2, tmp, FieldTT::Voiceclip::Val2)) { vc.val2 = static_cast<uint32_t>(tmp); m_dirty = true; QueueLiveTouch(LiveTouch::Voiceclip, idx); } }
                { int32_t tmp = static_cast<int32_t>(vc.val3);
                  if (RowI32Edit("##vc_val3", VoiceclipLabel::Clip, tmp, FieldTT::Voiceclip::Clip)) { vc.val3 = static_cast<uint32_t>(tmp); m_dirty = true; QueueLiveTouch(LiveTouch::Voiceclip, idx); } }
                ImGui::EndTable();
            }
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

// -------------------------------------------------------------
//  Properties subwindow  (3-panel for each of extraProp/startProp/endProp)
//  extraProp (tk_extraprops): terminator = type==0 && id==0
//  start/endProp (tk_fl_extraprops): terminator = id==reqListEnd (1100)
// -------------------------------------------------------------

// Navigation context passed to RenderPropSection for property-specific param links.
struct PropNavCtx {
    // 0x827b: projectile index
    const std::vector<ParsedProjectile>*           projBlk       = nullptr;
    bool*                                          projWinOpen   = nullptr;
    bool*                                          projWinFocus  = nullptr;
    int*                                           projWinSel    = nullptr;
    bool*                                          projWinScroll = nullptr;
    // 0x868f: throw-extra index
    const std::vector<std::pair<uint32_t,uint32_t>>* teGroups    = nullptr;
    MovesetEditorWindow::TwoLevelSel*              throwExtraSel = nullptr;
    bool*                                          throwsWinOpen = nullptr;
    bool*                                          throwsWinFocus = nullptr;
    // 0x860A-0x8613: hand animation/pose pool index
    AnimationManagerWindow*                        animMgr       = nullptr;
    // 0x838E / 0x8314: cinematic sequence -> Cinematics window (focus + highlight a row)
    bool*        cineWinOpen  = nullptr;
    bool*        cineWinFocus = nullptr;
    std::string* cineHlGroup  = nullptr;
    std::string* cineHlSub    = nullptr;
    int*         cineHlNum    = nullptr;
    bool*        cineScroll   = nullptr;
};

static void RenderPropSection(
    const char* outerChildId, const char* innerChildId, const char* detailChildId,
    std::vector<ParsedExtraProp>& block,
    const std::vector<ParsedRequirement>& reqBlk,
    MovesetEditorWindow::TwoLevelSel& sel,
    const char* listLabel,
    bool isExtraProp,
    MovesetEditorWindow::TwoLevelSel& reqWinSel,
    bool& reqWinOpen,
    bool& reqWinFocus,
    bool& dirty,
    PropNavCtx& navCtx,
    MotbinData& data,
    MovesetEditorWindow* win,
    void(*fixupFn)(MotbinData&, uint32_t, bool, bool),
    uint32_t(*countFn)(const MotbinData&, uint32_t),
    float& outerW, float& innerW)
{
    const uint32_t reqEnd = GameStatic::Get().data.reqListEnd;
    auto isPropEnd = [&](const ParsedExtraProp& e) -> bool {
        return isExtraProp ? (e.type == 0 && e.id == 0) : (e.id == reqEnd);
    };
    auto mkGroups = [&]{ return ComputeGroups(block, isPropEnd); };
    auto groups = mkGroups();

    // ---- Outer list ----
    ImGui::BeginChild(outerChildId, ImVec2(outerW, 0.0f), true);
    {
        const char* typeName = isExtraProp ? "Property-list" : "Fl-property-list";
        ImGui::TextDisabled("%s (%d)", listLabel, (int)groups.size());        ImGui::Separator();

        ListAction outerAct = ListAction::None;

        ImGui::BeginChild((std::string(outerChildId) + "_sl").c_str(), ImVec2(0, 0), false);
        for (int gi = 0; gi < (int)groups.size(); ++gi) {
            uint32_t items = groups[gi].second;
            char lbl[48]; snprintf(lbl, sizeof(lbl), "#%u  %u items##pg%d", groups[gi].first, items, gi);
            ImGui::PushID(gi);
            bool s = (sel.outer == gi);
            if (ImGui::Selectable(lbl, s)) { sel.outer = gi; sel.inner = 0; }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { sel.outer = gi; sel.inner = 0; }
            ListAction a = OuterListContextMenu(typeName);
            if (a != ListAction::None) outerAct = a;
            if (s && sel.scrollOuter) { ImGui::SetScrollHereY(0.5f); sel.scrollOuter = false; }
            ImGui::PopID();
        }
        { char bgId[80]; snprintf(bgId, sizeof(bgId), "%s_bg", outerChildId);
          ListAction a = OuterListBgMenu(bgId, typeName); if (a != ListAction::None) outerAct = a; }
        ImGui::EndChild();

        bool hasOuter = (sel.outer < (int)groups.size());
        if (outerAct == ListAction::Insert) {
            win->DisableLiveEditing();
            uint32_t insertPos = hasOuter
                ? groups[sel.outer].first + groups[sel.outer].second
                : (uint32_t)block.size();
            ParsedExtraProp term{};
            if (!isExtraProp) term.id = reqEnd;
            block.insert(block.begin() + insertPos, term);
            fixupFn(data, insertPos, true, false);
            sel.outer = hasOuter ? sel.outer + 1 : 0; sel.inner = 0; dirty = true;
            groups = mkGroups();
        } else if (outerAct == ListAction::Duplicate && hasOuter) {
            win->DisableLiveEditing();
            uint32_t gf = groups[sel.outer].first, gc = groups[sel.outer].second;
            for (uint32_t k = 0; k < gc; ++k) block.push_back(block[gf + k]);
            dirty = true; groups = mkGroups();
        } else if (outerAct == ListAction::Remove && hasOuter) {
            uint32_t gf = groups[sel.outer].first, gc = groups[sel.outer].second;
            uint32_t refs = countFn(data, gf);
            int co = sel.outer;
            auto doRem = [&block, &data, &dirty, &sel, fixupFn, gf, gc, co, win]() {
                for (int i = (int)gc - 1; i >= 0; --i) {
                    uint32_t pos = gf + (uint32_t)i;
                    fixupFn(data, pos, false, false);
                    block.erase(block.begin() + pos);
                }
                sel.outer = (std::max)(0, co - 1); sel.inner = 0; dirty = true;
                win->DisableLiveEditing();
            };
            if (refs > 0) {
                snprintf(win->m_removeConfirm.message, sizeof(win->m_removeConfirm.message),
                    "Property-list at index %u is referenced by %u location(s).\nRemove anyway?", gf, refs);
                win->m_removeConfirm.onConfirm = doRem; win->m_removeConfirm.callerViewportId = ImGui::GetWindowViewport()->ID; win->m_removeConfirm.pending = true;
            } else { doRem(); groups = mkGroups(); }
        }
    }
    ImGui::EndChild();

    VSplitter("##prop_sp1", &outerW, 100.0f, 260.0f);
    groups = mkGroups();

    // ---- Inner list ----
    ImGui::BeginChild(innerChildId, ImVec2(innerW, 0.0f), true);
    {
        bool hasOuter = (sel.outer < (int)groups.size());

        int innerReal = hasOuter ? (int)groups[sel.outer].second - 1 : 0;
        ImGui::TextDisabled("Properties (%d)", innerReal < 0 ? 0 : innerReal);        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        ImGui::BeginChild((std::string(innerChildId) + "_sl").c_str(), ImVec2(0, 0), false);
        hasOuter = (sel.outer < (int)groups.size());
        if (hasOuter)
        {
            uint32_t start = groups[sel.outer].first;
            uint32_t count = groups[sel.outer].second;
            for (uint32_t k = 0; k < count; ++k)
            {
                uint32_t idx = start + k;
                if (idx >= (uint32_t)block.size()) break;
                const ParsedExtraProp& e = block[idx];
                bool isTerm = isPropEnd(e);
                char lbl[48];
                if (isTerm)
                    snprintf(lbl, sizeof(lbl), "#%u  [END]##pi%u", k, idx);
                else {
                    const MovesetDataDict::PropEntry* de = MovesetDataDict::Get().GetPropEntry(e.id);
                    if (de && !de->function.empty())
                        snprintf(lbl, sizeof(lbl), "#%u  0x%.4X: %s##pi%u", k, e.id, de->function.c_str(), idx);
                    else
                        snprintf(lbl, sizeof(lbl), "#%u  0x%.4X ##pi%u", k, e.id, idx);
                }
                ImGui::PushID((int)k);
                if (isTerm) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f,0.5f,0.5f,1.0f));
                bool s = (sel.inner == (int)k);
                if (ImGui::Selectable(lbl, s, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) sel.inner = (int)k;
                if (isTerm) ImGui::PopStyleColor();

                bool canUp   = !isTerm && k > 0;
                bool canDown = !isTerm && (int)k < (int)count - 2;
                bool canInsB = isTerm ? true : (k > 0);
                bool canInsA = !isTerm;
                RowResult rr = ListRow(isTerm, canUp, canDown, !isTerm, !isTerm, canInsB, canInsA, s);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = (int)k; pendInsAfter = rr.insertAfter; }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action ----
        if (pendAct != ListAction::None && hasOuter && pendK >= 0) {
            uint32_t gf = groups[sel.outer].first, gc = groups[sel.outer].second;
            ParsedExtraProp ne{}; ne.req_list_idx = 0;
            if (isExtraProp) ne.type = 32769;
            if (ApplyRowAction2Level(win, data, dirty, sel.inner, block, gf, gc, pendAct, pendK, pendInsAfter,
                                     fixupFn, countFn, ne, "Property",
                                     isExtraProp ? MovesetEditorWindow::LiveTouch::ExtraProp
                                                 : (/* start vs end distinguished by block ptr */
                                                    (&block == &data.startPropBlock)
                                                        ? MovesetEditorWindow::LiveTouch::StartProp
                                                        : MovesetEditorWindow::LiveTouch::EndProp)))
                groups = mkGroups();
        }
    }
    ImGui::EndChild();

    VSplitter("##prop_sp2", &innerW, 100.0f, 160.0f);
    ImGui::BeginChild(detailChildId, ImVec2(0.0f, 0.0f), false);
    if (sel.outer < (int)groups.size())
    {
        uint32_t start = groups[sel.outer].first;
        uint32_t idx = start + (uint32_t)sel.inner;
        if (idx < (uint32_t)block.size())
        {
            ParsedExtraProp& e = block[idx];
            auto liveProp = [&]() {
                dirty = true;
                if (!win) return;
                const auto kind = isExtraProp ? MovesetEditorWindow::LiveTouch::ExtraProp
                    : (&block == &data.startPropBlock) ? MovesetEditorWindow::LiveTouch::StartProp
                    : MovesetEditorWindow::LiveTouch::EndProp;
                win->QueueLiveTouch(kind, idx);
            };

            static constexpr ImVec4 kBlockBg = {0.14f, 0.14f, 0.18f, 1.00f};
            static constexpr ImVec4 kGreen   = {0.30f, 0.88f, 0.42f, 1.00f};
            static constexpr ImVec4 kPink    = {1.00f, 0.50f, 0.65f, 1.0f};
            static constexpr ImVec4 kRed     = {0.90f, 0.30f, 0.30f, 1.0f};

            const ImGuiStyle& sty = ImGui::GetStyle();

            const float kArrowW = ImGui::GetFrameHeight() * 0.38f;
            const float kBtnW   = ImGui::CalcTextSize("Go ").x + kArrowW
                                + sty.FramePadding.x * 2.0f + 4.0f;
            auto GoButton = [&](const char* id, bool valid) -> bool {
                if (!valid) ImGui::BeginDisabled();
                const float  h   = ImGui::GetFrameHeight();
                bool clicked     = ImGui::InvisibleButton(id, ImVec2(kBtnW, h));
                const ImVec2 p0  = ImGui::GetItemRectMin();
                const ImVec2 p1  = ImGui::GetItemRectMax();
                const bool   hov = ImGui::IsItemHovered();
                const bool   act = ImGui::IsItemActive();
                ImDrawList*  dl  = ImGui::GetWindowDrawList();
                dl->AddRectFilled(p0, p1,
                    ImGui::GetColorU32(act ? ImGuiCol_ButtonActive : hov ? ImGuiCol_ButtonHovered : ImGuiCol_Button),
                    sty.FrameRounding);
                dl->AddRect(p0, p1, ImGui::GetColorU32(ImGuiCol_Border), sty.FrameRounding);
                const ImU32  col    = ImGui::GetColorU32(ImGuiCol_Text);
                const char*  txt    = "Go ";
                const ImVec2 txtSz  = ImGui::CalcTextSize(txt);
                const float  totalW = txtSz.x + kArrowW;
                const float  startX = p0.x + (kBtnW - totalW) * 0.5f;
                const float  midY   = (p0.y + p1.y) * 0.5f;
                const float  arrowH = h * 0.30f;
                dl->AddText(ImVec2(startX, midY - txtSz.y * 0.5f), col, txt);
                dl->AddTriangleFilled(
                    ImVec2(startX + txtSz.x,           midY - arrowH * 0.5f),
                    ImVec2(startX + txtSz.x,           midY + arrowH * 0.5f),
                    ImVec2(startX + txtSz.x + kArrowW, midY), col);
                if (!valid) ImGui::EndDisabled();
                return clicked && valid;
            };

            // --- Block 1: frame / _0x4 / property / requirements ---
            // Each field: stacked label (TextLineH) + input (FrameH) + spacing*2
            const float fH1    = ImGui::GetTextLineHeight() + ImGui::GetFrameHeight() + sty.ItemSpacing.y * 2.0f;
            const int   b1Rows = isExtraProp ? 4 : 2;
            const float b1H    = fH1 * b1Rows - sty.ItemSpacing.y
                               + ImGui::GetTextLineHeightWithSpacing() * 2.0f
                               + sty.WindowPadding.y * 2.0f;

            std::string b1Id = std::string(detailChildId) + "_b1";
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
            if (ImGui::BeginChild(b1Id.c_str(), ImVec2(-1.0f, b1H), ImGuiChildFlags_Borders))
            {
                if (isExtraProp) {
                    // frame
                    ImGui::TextDisabled("%s", ExtraPropLabel::Frame); ShowFieldTooltip(FieldTT::ExtraProp::Frame);
                    ImGui::SetNextItemWidth(-1.0f);
                    int ftmp = (int)e.type;
                    if (ImGui::InputInt("##ep_type", &ftmp, 0, 0)) { e.type = (uint32_t)ftmp; liveProp(); }


                }

                // property
                ImGui::TextDisabled("%s", ExtraPropLabel::Property); ShowFieldTooltip(FieldTT::ExtraProp::Property);
                ImGui::SetNextItemWidth(-1.0f);
                char bufId[14]; snprintf(bufId, sizeof(bufId), "0x%X", e.id);
                ImGui::InputText("##ep_id", bufId, sizeof(bufId));
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    const char* p = bufId;
                    if (p[0]=='0' && (p[1]=='x'||p[1]=='X')) p += 2;
                    e.id = (uint32_t)strtoul(p, nullptr, 16); liveProp();
                }

                // requirements (navigable)
                bool reqValid = (e.req_list_idx != 0xFFFFFFFF) && (e.req_list_idx < (uint32_t)reqBlk.size());
                ImGui::PushStyleColor(ImGuiCol_Text, reqValid ? kGreen : kPink);
                ImGui::TextUnformatted(ExtraPropLabel::Requirements);
                ImGui::PopStyleColor();
                ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
                int reqTmp = (e.req_list_idx == 0xFFFFFFFF) ? -1 : (int)e.req_list_idx;
                if (ImGui::InputInt("##prop_req_idx", &reqTmp, 0, 0)) {
                    e.req_list_idx = (reqTmp < 0) ? 0xFFFFFFFF : (uint32_t)reqTmp;
                    liveProp();
                }
                ImGui::SameLine();
                if (GoButton("##req_go", reqValid)) {
                    auto grps = ComputeGroups(reqBlk, +[](const ParsedRequirement& rr)->bool{ return rr.req==GameStatic::Get().data.reqListEnd; });
                    int gi = FindGroupOuter(grps, e.req_list_idx);
                    if (gi >= 0) { reqWinSel.outer = gi; reqWinSel.inner = 0; reqWinSel.scrollOuter = true; }
                    reqWinOpen = true; reqWinFocus = true;
                }

                // property dict display
                const MovesetDataDict::PropEntry* pe = MovesetDataDict::Get().GetPropEntry(e.id);
                if (pe) {
                    ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
                    ImGui::TextUnformatted(pe->function.c_str());
                    ImGui::PopStyleColor();
                    if (!pe->tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                        ImGui::SetTooltip("%s", pe->tooltip.c_str());
                    if (!pe->param.empty())
                        ImGui::TextDisabled("param: %s", pe->param.c_str());
                    else
                        ImGui::TextDisabled(" ");
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, kRed);
                    ImGui::TextUnformatted("Unknown");
                    ImGui::PopStyleColor();
                    ImGui::TextDisabled(" ");
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();

            ImGui::Spacing();

            // --- Block 2: params[0-4] ---
            // RowPU32: optional green param label row only when GetParamLabel is non-empty.
            const float fieldRowH = ImGui::GetFrameHeight() + sty.ItemSpacing.y;
            const float paramLabelRowH = ImGui::GetTextLineHeightWithSpacing();
            float b2ContentH = 0.0f;
            auto isHandAnimProp = [](uint32_t id) {
                return id >= 0x860F && id <= 0x8613;
            };
            auto isHandPoseProp = [](uint32_t id) {
                return id >= 0x860A && id <= 0x860D;
            };
            if (isHandAnimProp(e.id)) {
                b2ContentH += fieldRowH + paramLabelRowH;  // 입력행 + 이름 힌트행
            } else if (e.id == 0x877d || e.id == 0x827b || e.id == 0x868f ||
                       e.id == 0x838E || e.id == 0x8314) {
                b2ContentH += fieldRowH;
            } else if (isHandPoseProp(e.id)) {
                b2ContentH += 2 * fieldRowH + paramLabelRowH;  // pose combo + blend input + decoded label
            } else if (e.id == 0x860E) {
                b2ContentH += fieldRowH + paramLabelRowH;  // blend input + decoded label
            } else {
                b2ContentH += fieldRowH;
                const char* pl0 = MovesetDataDict::Get().GetParamLabel(e.id, 0, e.value);
                if (pl0 && pl0[0])
                    b2ContentH += paramLabelRowH;
            }
            const uint32_t* epVals[4] = { &e.value2, &e.value3, &e.value4, &e.value5 };
            for (int pi = 0; pi < 4; ++pi) {
                b2ContentH += fieldRowH;
                const char* pl = MovesetDataDict::Get().GetParamLabel(e.id, pi + 1, *epVals[pi]);
                if (pl && pl[0])
                    b2ContentH += paramLabelRowH;
            }
            const float b2H = b2ContentH - sty.ItemSpacing.y + sty.WindowPadding.y * 2.0f;

            std::string b2Id = std::string(detailChildId) + "_b2";
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
            if (ImGui::BeginChild(b2Id.c_str(), ImVec2(-1.0f, b2H), ImGuiChildFlags_Borders))
            {
                constexpr ImGuiTableFlags kTF = ImGuiTableFlags_SizingFixedFit;
                std::string tb2Id = std::string(detailChildId) + "_tb2";
                if (ImGui::BeginTable(tb2Id.c_str(), 2, kTF, ImVec2(-1.0f, 0.0f))) {
                    ImGui::TableSetupColumn("##pl", ImGuiTableColumnFlags_WidthFixed);
                    ImGui::TableSetupColumn("##pv", ImGuiTableColumnFlags_WidthStretch);

                    auto RowPU32 = [&](const char* id, const char* lbl, uint32_t& v, const FieldTooltip& tt = {}, int pIndex = 0) {
                        const char* paramLabel = MovesetDataDict::Get().GetParamLabel(e.id, pIndex, v);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                        int tmp = (int)v;
                        if (ImGui::InputInt(id, &tmp, 0, 0)) { v = (uint32_t)tmp; liveProp(); }

                        if (paramLabel && paramLabel[0]) {
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(1);
                            ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
                            ImGui::TextUnformatted(paramLabel);
                            ImGui::PopStyleColor();
                        }
                    };
                    auto RowPHex32 = [&](const char* id, const char* lbl, uint32_t& v, const FieldTooltip& tt = {}) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(tt);
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                        char buf[14]; snprintf(buf, sizeof(buf), "0x%08X", v);
                        ImGui::InputText(id, buf, sizeof(buf));
                        if (ImGui::IsItemDeactivatedAfterEdit()) {
                            const char* p = buf;
                            if (p[0]=='0' && (p[1]=='x'||p[1]=='X')) p += 2;
                            v = (uint32_t)strtoul(p, nullptr, 16); liveProp();
                        }
                    };

                    char p0lbl[64];
                    // if (e.id == 0x87f8)
                    // {
                    //     snprintf(p0lbl, sizeof(p0lbl), "%s   (Dialogues)", ExtraPropLabel::Param0);
                    //     RowPHex32("##ep_v1_dlg", p0lbl, e.value, FieldTT::ExtraProp::Param0);
                    // }
                    // else if (e.id == 0x877b)
                    // {
                    //     snprintf(p0lbl, sizeof(p0lbl), "%s   (Dialogues)", ExtraPropLabel::Param0);
                    //     RowPU32("##ep_v1_877b", p0lbl, e.value, FieldTT::ExtraProp::Param0);
                    // }
                    // else 
                    if (e.id == 0x877d)
                    {
                        RowPHex32("##ep_v1_877d", ExtraPropLabel::Param0, e.value, FieldTT::ExtraProp::Param0);
                    }
                    else if (e.id == 0x827b)
                    {
                        snprintf(p0lbl, sizeof(p0lbl), "%s   (Projectiles)", ExtraPropLabel::Param0);
                        bool projValid = navCtx.projBlk && (e.value < (uint32_t)navCtx.projBlk->size());
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", p0lbl);
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
                        int vtmp = (int)e.value;
                        if (ImGui::InputInt("##ep_v1_proj", &vtmp, 0, 0)) { e.value = (uint32_t)vtmp; liveProp(); }
                        ImGui::SameLine();
                        if (GoButton("##proj_go", projValid) && navCtx.projWinOpen) {
                            *navCtx.projWinSel = (int)e.value; *navCtx.projWinScroll = true; *navCtx.projWinOpen = true;
                            if (navCtx.projWinFocus) *navCtx.projWinFocus = true;
                        }
                    }
                    else if (e.id == 0x868f)
                    {
                        snprintf(p0lbl, sizeof(p0lbl), "%s   (Throws)", ExtraPropLabel::Param0);
                        bool teValid = navCtx.teGroups && !navCtx.teGroups->empty() &&
                                       (e.value < (uint32_t)navCtx.teGroups->back().first + navCtx.teGroups->back().second);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", p0lbl);
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
                        int vtmp = (int)e.value;
                        if (ImGui::InputInt("##ep_v1_te", &vtmp, 0, 0)) { e.value = (uint32_t)vtmp; liveProp(); }
                        ImGui::SameLine();
                        if (GoButton("##te_go", teValid) && navCtx.throwExtraSel && navCtx.throwsWinOpen) {
                            int gi = FindGroupOuter(*navCtx.teGroups, e.value);
                            if (gi >= 0) { navCtx.throwExtraSel->outer = gi; navCtx.throwExtraSel->inner = 0; navCtx.throwExtraSel->scrollOuter = true; }
                            *navCtx.throwsWinOpen = true;
                            if (navCtx.throwsWinFocus) *navCtx.throwsWinFocus = true;
                        }
                    }
                    else if (e.id == 0x838E)
                    {
                        // rage 5/6/7 or throw 8+ -> highlight in the Cinematics window
                        std::string cat, sub; int nn = -1; bool mapped = false;
                        if      (e.value == 5) { cat = "rage"; sub = "pre";      mapped = true; }
                        else if (e.value == 6) { cat = "rage"; sub = "finish";   mapped = true; }
                        else if (e.value == 7) { cat = "rage"; sub = "finishko"; mapped = true; }
                        else if (e.value >= 8) { cat = "throw"; nn = (int)e.value - 8; mapped = true; }
                        snprintf(p0lbl, sizeof(p0lbl), "%s   (Cinematics)", ExtraPropLabel::Param0);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", p0lbl);
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
                        int vtmp = (int)e.value;
                        if (ImGui::InputInt("##ep_v1_838e", &vtmp, 0, 0)) { e.value = (uint32_t)vtmp; liveProp(); }
                        ImGui::SameLine();
                        if (GoButton("##cine_go", mapped) && navCtx.cineWinOpen) {
                            *navCtx.cineWinOpen = true;
                            if (navCtx.cineWinFocus) *navCtx.cineWinFocus = true;
                            if (cat == "rage") { *navCtx.cineHlGroup = "rage"; *navCtx.cineHlSub = sub; *navCtx.cineHlNum = -1; }
                            else               { *navCtx.cineHlGroup = "throw"; navCtx.cineHlSub->clear(); *navCtx.cineHlNum = nn; }
                            *navCtx.cineScroll = true;
                        }
                    }
                    else if (e.id == 0x8314)
                    {
                        // intro/outro resolved from the paired 0x8313 (Set Drama Type) in this group;
                        // no 0x8313 at all = lose camera (game 3.03+, see CinematicPaths)
                        int dtype = -1;
                        uint32_t gend = start + groups[sel.outer].second;
                        for (uint32_t k = start; k < gend && k < (uint32_t)block.size(); ++k)
                            if (block[k].id == 0x8313) { dtype = (int)block[k].value; break; }
                        bool camType = (dtype == 1 || dtype == 2 || dtype == -1);
                        snprintf(p0lbl, sizeof(p0lbl), "%s   (Cinematics)", ExtraPropLabel::Param0);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", p0lbl);
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
                        int vtmp = (int)e.value;
                        if (ImGui::InputInt("##ep_v1_8314", &vtmp, 0, 0)) { e.value = (uint32_t)vtmp; liveProp(); }
                        ImGui::SameLine();
                        if (GoButton("##cine_go2", camType) && navCtx.cineWinOpen) {
                            *navCtx.cineWinOpen = true;
                            if (navCtx.cineWinFocus) *navCtx.cineWinFocus = true;
                            *navCtx.cineHlGroup = (dtype == 1) ? "intro" : (dtype == -1) ? "lose" : "outro";
                            navCtx.cineHlSub->clear();
                            *navCtx.cineHlNum = (int)e.value;
                            *navCtx.cineScroll = true;
                        }
                    }
                    else if (isHandAnimProp(e.id))
                    {
                        bool hasMgr = navCtx.animMgr != nullptr;
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("Hand Anim");
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-(kBtnW + sty.ItemSpacing.x));
                        int vtmp = (int)e.value;
                        if (ImGui::InputInt("##ep_v1_hand", &vtmp, 0, 0)) { e.value = (uint32_t)vtmp; liveProp(); }
                        ImGui::SameLine();
                        if (GoButton("##hand_go", hasMgr)) {
                            if (win) win->OpenAnimationManager();
                            navCtx.animMgr->NavigateByHandKeyIdx((int)e.value);
                        }

                        // Name hint: resolve moveList[1][e.value] → pool[1] → name
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(1);
                        std::string animName = hasMgr
                            ? navCtx.animMgr->GetNameForHandKeyIdx((int)e.value) : "";
                        bool nameValid = !animName.empty();
                        ImGui::PushStyleColor(ImGuiCol_Text, nameValid ? kGreen : kPink);
                        char decodedHand[128];
                        if (nameValid)
                            snprintf(decodedHand, sizeof(decodedHand), "Hand Key #%u : %s", e.value, animName.c_str());
                        else
                            snprintf(decodedHand, sizeof(decodedHand), "Hand Key #%u : (invalid index)", e.value);
                        ImGui::TextUnformatted(decodedHand);
                        ImGui::PopStyleColor();
                    }
                    else if (isHandPoseProp(e.id))
                    {
                        uint32_t poseIdx    = e.value >> 8;
                        uint32_t blendFrames = e.value & 0xFF;
                        const int kMaxPose  = ((int)poseIdx + 1 > 64) ? (int)poseIdx + 1 : 64;

                        // Row 1: pose index dropdown
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("Pose");
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                        char posePreview[24];
                        snprintf(posePreview, sizeof(posePreview), "Pose #%u", poseIdx);
                        if (ImGui::BeginCombo("##ep_pose_idx", posePreview, ImGuiComboFlags_HeightLarge))
                        {
                            for (int i = 0; i < kMaxPose; ++i)
                            {
                                char item[24];
                                snprintf(item, sizeof(item), "Pose #%d", i);
                                bool sel = ((int)poseIdx == i);
                                if (ImGui::Selectable(item, sel))
                                {
                                    e.value = ((uint32_t)i << 8) | blendFrames;
                                    poseIdx = (uint32_t)i;
                                    liveProp();
                                }
                                if (sel) ImGui::SetItemDefaultFocus();
                            }
                            ImGui::EndCombo();
                        }

                        // Row 2: blend frames input
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("Blend");
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                        int btmp = (int)blendFrames;
                        if (ImGui::InputInt("##ep_blend_frames", &btmp, 1, 10))
                        {
                            btmp = btmp < 0 ? 0 : btmp > 255 ? 255 : btmp;
                            e.value = (poseIdx << 8) | (uint32_t)btmp;
                            blendFrames = (uint32_t)btmp;
                            liveProp();
                        }

                        // Row 3: decoded summary
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(1);
                        ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
                        char decoded[64];
                        snprintf(decoded, sizeof(decoded), "Pose #%u  |  blend: %u frames", poseIdx, blendFrames);
                        ImGui::TextUnformatted(decoded);
                        ImGui::PopStyleColor();
                    }
                    else if (e.id == 0x860E)
                    {
                        // param is raw blend duration; poses are hardcoded (Left #1, Right #2)
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("Blend");
                        ImGui::TableSetColumnIndex(1); ImGui::SetNextItemWidth(-1.0f);
                        int btmp860e = (int)e.value;
                        if (ImGui::InputInt("##ep_860e_blend", &btmp860e, 1, 10))
                        {
                            btmp860e = btmp860e < 0 ? 0 : btmp860e > 255 ? 255 : btmp860e;
                            e.value = (uint32_t)btmp860e;
                            liveProp();
                        }
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(1);
                        ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
                        char decoded860e[64];
                        snprintf(decoded860e, sizeof(decoded860e),
                                 "blend: %u frames  |  Left: Pose #1, Right: Pose #2", e.value);
                        ImGui::TextUnformatted(decoded860e);
                        ImGui::PopStyleColor();
                    }
                    else
                    {
                        RowPU32("##ep_v1", ExtraPropLabel::Param0, e.value, FieldTT::ExtraProp::Param0, 0);
                    }

                    RowPU32("##ep_v2", ExtraPropLabel::Param1, e.value2, FieldTT::ExtraProp::Param1, 1);
                    RowPU32("##ep_v3", ExtraPropLabel::Param2, e.value3, FieldTT::ExtraProp::Param2, 2);
                    RowPU32("##ep_v4", ExtraPropLabel::Param3, e.value4, FieldTT::ExtraProp::Param3, 3);
                    RowPU32("##ep_v5", ExtraPropLabel::Param4, e.value5, FieldTT::ExtraProp::Param4, 4);
                    ImGui::EndTable();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndChild();
}

static std::vector<std::pair<uint32_t,uint32_t>>
ComputeOtherPropGroups(const std::vector<ParsedExtraProp>& block,
                       const std::vector<ParsedRequirement>&)
{
    std::vector<std::pair<uint32_t,uint32_t>> groups;
    uint32_t start = 0;
    for (uint32_t i = 0; i < (uint32_t)block.size(); ++i)
    {
        if (block[i].id == GameStatic::Get().data.reqListEnd)  // id == reqListEnd (1100) is the terminator for fl_extraprops (start/end props)
        {
            groups.push_back({start, i - start + 1});
            start = i + 1;
        }
    }
    if (start < (uint32_t)block.size())
        groups.push_back({start, (uint32_t)block.size() - start});
    return groups;
}

void MovesetEditorWindow::RenderSubWin_Properties()
{
    if (!m_propertiesWin.open) return;
    // Bring-to-front: skip one frame so the window re-appears and ImGui auto-focuses it.
    if (m_propertiesWin.pendingFocus) { m_propertiesWin.pendingFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("Properties", 960.0f, 600.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Properties##blkwin").c_str(), &m_propertiesWin.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    const auto& reqBlk = m_data.requirementBlock;

    // Pre-compute throw-extra groups for 0x868f navigation
    auto isTeEnd = +[](const ParsedThrowExtra& t) -> bool {
        return t.pick_probability == 0 && t.camera_type == 0 &&
               t.left_side_camera_data == 0 && t.right_side_camera_data == 0 &&
               t.additional_rotation == 0;
    };
    auto teGroups = ComputeGroups(m_data.throwExtraBlock, isTeEnd);

    PropNavCtx navCtx;
    navCtx.projBlk       = &m_data.projectileBlock;
    navCtx.projWinOpen   = &m_projectileWin.open;
    navCtx.projWinFocus  = &m_projectileWin.pendingFocus;
    navCtx.projWinSel    = &m_projectileWin.selectedIdx;
    navCtx.projWinScroll = &m_projectileWin.scrollPending;
    navCtx.teGroups      = &teGroups;
    navCtx.throwExtraSel = &m_throwsWin.extraSel;
    navCtx.throwsWinOpen = &m_throwsWin.open;
    navCtx.throwsWinFocus = &m_throwsWin.pendingFocus;
    navCtx.animMgr       = m_animMgr.get();
    navCtx.cineWinOpen   = &m_cineWinOpen;
    navCtx.cineWinFocus  = &m_cineWinFocus;
    navCtx.cineHlGroup   = &m_cineHlGroup;
    navCtx.cineHlSub     = &m_cineHlSub;
    navCtx.cineHlNum     = &m_cineHlNum;
    navCtx.cineScroll    = &m_cineScrollPending;

    if (!ImGui::BeginTabBar("##prop_tabs")) { ImGui::End(); return; }

    // Consume pendingTab once so the flag fires for exactly one frame
    const int pendingTab = m_propertiesWin.pendingTab;
    m_propertiesWin.pendingTab = -1;

    if (ImGui::BeginTabItem("Extra", nullptr,
            pendingTab == 0 ? ImGuiTabItemFlags_SetSelected : 0))
    {
        RenderPropSection("##epo","##epi","##epd",
            m_data.extraPropBlock, reqBlk, m_propertiesWin.epSel,
            "property-lists", true, m_reqWinSel, m_reqWinOpen, m_reqWinFocus, m_dirty, navCtx,
            m_data, this, FixupRef_ExtraProp, CountRefs_ExtraProp,
            SectionW("ep_outer", 200.0f), SectionW("ep_inner", 200.0f));
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Start", nullptr,
            pendingTab == 1 ? ImGuiTabItemFlags_SetSelected : 0))
    {
        RenderPropSection("##spo","##spi","##spd",
            m_data.startPropBlock, reqBlk, m_propertiesWin.spSel,
            "start-property-lists", false, m_reqWinSel, m_reqWinOpen, m_reqWinFocus, m_dirty, navCtx,
            m_data, this, FixupRef_StartProp, CountRefs_StartProp,
            SectionW("sp_outer", 200.0f), SectionW("sp_inner", 200.0f));
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("End", nullptr,
            pendingTab == 2 ? ImGuiTabItemFlags_SetSelected : 0))
    {
        RenderPropSection("##npo","##npi","##npd",
            m_data.endPropBlock, reqBlk, m_propertiesWin.npSel,
            "end-property-lists", false, m_reqWinSel, m_reqWinOpen, m_reqWinFocus, m_dirty, navCtx,
            m_data, this, FixupRef_EndProp, CountRefs_EndProp,
            SectionW("np_outer", 200.0f), SectionW("np_inner", 200.0f));
        ImGui::EndTabItem();
    }

    ImGui::EndTabBar();
    ImGui::End();
}

// -------------------------------------------------------------
//  Throws subwindow
//  Left panel  : throw list + detail  (side, throwextra link)
//  Right panel : throw_extra list + detail  (5 fields)
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSubWin_Throws()
{
    if (!m_throwsWin.open) return;
    // Bring-to-front: skip one frame so the window re-appears and ImGui auto-focuses it.
    if (m_throwsWin.pendingFocus) { m_throwsWin.pendingFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("Throws", 760.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Throws##blkwin").c_str(), &m_throwsWin.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    auto& th  = m_data.throwBlock;
    auto& te  = m_data.throwExtraBlock;

    auto isTeEnd = +[](const ParsedThrowExtra& t) -> bool {
        return t.pick_probability == 0 && t.camera_type == 0 &&
               t.left_side_camera_data == 0 && t.right_side_camera_data == 0 &&
               t.additional_rotation == 0;
    };
    auto mkTeGroups = [&]{ return ComputeGroups(te, isTeEnd); };
    auto teGroups = mkTeGroups();

    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float totalW  = ImGui::GetContentRegionAvail().x;
    float& leftW = SectionW("th_left", 0.0f);
    if (leftW <= 0.0f) leftW = totalW * 0.25f;
    const float listH   = 160.0f;

    // ---- Left: throw list + detail ----
    ImGui::BeginChild("##th_left", ImVec2(leftW, 0.0f), false);
    {
        ImGui::BeginChild("##thlist", ImVec2(0.0f, listH), true);
        {
            int thTotal = (int)th.size();
            ImGui::TextDisabled("Throws (%d)", thTotal);            ImGui::Separator();

            ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

            ImGui::BeginChild("##thlist_sl", ImVec2(0, 0), false);
            for (int i = 0; i < (int)th.size(); ++i)
            {
                char lbl[48]; snprintf(lbl, sizeof(lbl), "#%d  0x%llX", i, (unsigned long long)th[i].side);
                ImGui::PushID(i);
                bool sel = (m_throwsWin.throwSel == i);
                if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) m_throwsWin.throwSel = i;
                if (sel && m_throwsWin.throwScrollPending)
                {
                    ImGui::SetScrollHereY(0.5f);
                    m_throwsWin.throwScrollPending = false;
                }
                RowResult rr = ListRow(false, i > 0, i < (int)th.size() - 1, true, true, true, true, sel, /*insertOnly*/true);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = i; pendInsAfter = rr.insertAfter; }
                ImGui::PopID();
            }
            ImGui::EndChild();

            // ---- Apply the deferred row action (flat, unreferenced) ----
            if (pendAct != ListAction::None && pendK >= 0) {
                ParsedThrow nt{}; nt.throwextra_idx = 0xFFFFFFFF;
                ApplyRowActionFlat(this, m_data, m_dirty, m_throwsWin.throwSel, th,
                                   pendAct, pendK, pendInsAfter,
                                   nullptr, nullptr, nullptr, nt, "Throw", LiveTouch::Throw);
            }
        }
        ImGui::EndChild();

        if (m_throwsWin.throwSel >= 0 && m_throwsWin.throwSel < (int)th.size())
        {
            ParsedThrow& t = m_data.throwBlock[m_throwsWin.throwSel];
            ImGui::TextDisabled("throw #%d", m_throwsWin.throwSel); ImGui::Separator();
            if (BeginPropTable("##thdt"))
            {
                if (RowHex64Edit("##th_side", ThrowLabel::Side, t.side, FieldTT::Throw::Side)) m_dirty = true;
                {
                    bool valid = (t.throwextra_idx != 0xFFFFFFFF) &&
                                 (t.throwextra_idx < (uint32_t)te.size());
                    auto r = RowIdxEditLink("##th_extra_idx", ThrowLabel::ThrowExtra, t.throwextra_idx, valid);
                    if (r.changed) m_dirty = true;
                    if (r.navigate)
                    {
                        // navigate to the group that contains throwextra_idx
                        for (int gi = 0; gi < (int)teGroups.size(); ++gi)
                        {
                            uint32_t gs = teGroups[gi].first;
                            uint32_t gc = teGroups[gi].second;
                            if (t.throwextra_idx >= gs && t.throwextra_idx < gs + gc)
                            {
                                m_throwsWin.extraSel.outer       = gi;
                                m_throwsWin.extraSel.inner       = (int)(t.throwextra_idx - gs);
                                m_throwsWin.extraSel.scrollOuter = true;
                                break;
                            }
                        }
                    }
                }
                ImGui::EndTable();
            }
        }
    }
    ImGui::EndChild();

    VSplitter("##th_sp", &leftW, 120.0f, 320.0f);

    // ---- Right: throw_extra 3-panel (outer groups | inner items | detail) ----
    ImGui::BeginChild("##te_right", ImVec2(0.0f, 0.0f), false);
    {
        float& teOuterW = SectionW("te_outer", 0.0f);
        float& teInnerW = SectionW("te_inner", 0.0f);
        {
            float def = ImGui::GetContentRegionAvail().x / 3.0f - spacing;
            if (teOuterW <= 0.0f) teOuterW = def;
            if (teInnerW <= 0.0f) teInnerW = def;
        }

        // Outer groups
        ImGui::BeginChild("##te_outer", ImVec2(teOuterW, 0.0f), true);
        {
            ImGui::TextDisabled("throw_extra lists (%d)", (int)teGroups.size());            ImGui::Separator();

            ListAction outerAct = ListAction::None;

            ImGui::BeginChild("##te_outer_sl", ImVec2(0, 0), false);
            for (int gi = 0; gi < (int)teGroups.size(); ++gi) {
                uint32_t items = teGroups[gi].second;
                char lbl[48]; snprintf(lbl, sizeof(lbl), "#%u  %u items##teg%d", teGroups[gi].first, items, gi);
                ImGui::PushID(gi);
                bool s = (m_throwsWin.extraSel.outer == gi);
                if (ImGui::Selectable(lbl, s)) { m_throwsWin.extraSel.outer = gi; m_throwsWin.extraSel.inner = 0; }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { m_throwsWin.extraSel.outer = gi; m_throwsWin.extraSel.inner = 0; }
                ListAction a = OuterListContextMenu("ThrowExtra-list");
                if (a != ListAction::None) outerAct = a;
                if (s && m_throwsWin.extraSel.scrollOuter) { ImGui::SetScrollHereY(0.5f); m_throwsWin.extraSel.scrollOuter = false; }
                ImGui::PopID();
            }
            { ListAction a = OuterListBgMenu("##te_outer_bg", "ThrowExtra-list"); if (a != ListAction::None) outerAct = a; }
            ImGui::EndChild();

            bool hasOuter = (m_throwsWin.extraSel.outer < (int)teGroups.size());
            if (outerAct == ListAction::Insert) {
                DisableLiveEditing();
                uint32_t insertPos = hasOuter
                    ? teGroups[m_throwsWin.extraSel.outer].first + teGroups[m_throwsWin.extraSel.outer].second
                    : (uint32_t)te.size();
                te.insert(te.begin() + insertPos, ParsedThrowExtra{});  // all zero → [END]
                FixupRef_ThrowExtra(m_data, insertPos, true);
                m_throwsWin.extraSel.outer = hasOuter ? m_throwsWin.extraSel.outer + 1 : 0;
                m_throwsWin.extraSel.inner = 0; m_dirty = true;
                teGroups = mkTeGroups();
            } else if (outerAct == ListAction::Duplicate && hasOuter) {
                DisableLiveEditing();
                uint32_t gf = teGroups[m_throwsWin.extraSel.outer].first, gc = teGroups[m_throwsWin.extraSel.outer].second;
                for (uint32_t k = 0; k < gc; ++k) te.push_back(te[gf + k]);
                m_dirty = true; teGroups = mkTeGroups();
            } else if (outerAct == ListAction::Remove && hasOuter) {
                uint32_t gf = teGroups[m_throwsWin.extraSel.outer].first, gc = teGroups[m_throwsWin.extraSel.outer].second;
                uint32_t refs = CountRefs_ThrowExtra(m_data, gf);
                int co = m_throwsWin.extraSel.outer;
                auto doRem = [this, gf, gc, co]() {
                    for (int i = (int)gc - 1; i >= 0; --i) {
                        uint32_t pos = gf + (uint32_t)i;
                        FixupRef_ThrowExtra(m_data, pos, false);
                        m_data.throwExtraBlock.erase(m_data.throwExtraBlock.begin() + pos);
                    }
                    m_throwsWin.extraSel.outer = (std::max)(0, co - 1); m_throwsWin.extraSel.inner = 0; m_dirty = true;
                    DisableLiveEditing();
                };
                if (refs > 0) {
                    snprintf(m_removeConfirm.message, sizeof(m_removeConfirm.message),
                        "ThrowExtra-list at index %u is referenced by %u location(s).\nRemove anyway?", gf, refs);
                    m_removeConfirm.onConfirm = doRem; m_removeConfirm.callerViewportId = ImGui::GetWindowViewport()->ID; m_removeConfirm.pending = true;
                } else { doRem(); teGroups = mkTeGroups(); }
            }
        }
        ImGui::EndChild();

        VSplitter("##te_sp1", &teOuterW, 80.0f, 180.0f);
        teGroups = mkTeGroups();

        // Inner items
        ImGui::BeginChild("##te_inner", ImVec2(teInnerW, 0.0f), true);
        {
            bool hasOuter = (m_throwsWin.extraSel.outer < (int)teGroups.size());

            int innerReal = hasOuter ? (int)teGroups[m_throwsWin.extraSel.outer].second - 1 : 0;
            ImGui::TextDisabled("ThrowExtras (%d)", innerReal < 0 ? 0 : innerReal);            ImGui::Separator();

            ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

            ImGui::BeginChild("##te_inner_sl", ImVec2(0, 0), false);
            hasOuter = (m_throwsWin.extraSel.outer < (int)teGroups.size());
            if (hasOuter)
            {
                uint32_t start = teGroups[m_throwsWin.extraSel.outer].first;
                uint32_t count = teGroups[m_throwsWin.extraSel.outer].second;
                for (uint32_t k = 0; k < count; ++k)
                {
                    uint32_t idx = start + k;
                    if (idx >= (uint32_t)te.size()) break;
                    const bool isEnd = isTeEnd(te[idx]);
                    char lbl[32];
                    if (isEnd) snprintf(lbl, sizeof(lbl), "#%u  [END]##tei%u", k, idx);
                    else        snprintf(lbl, sizeof(lbl), "#%u##tei%u", k, idx);
                    ImGui::PushID((int)k);
                    if (isEnd) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 0.5f, 0.5f, 1.0f));
                    bool sel = (m_throwsWin.extraSel.inner == (int)k);
                    if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) m_throwsWin.extraSel.inner = (int)k;
                    if (isEnd) ImGui::PopStyleColor();

                    bool canUp   = !isEnd && k > 0;
                    bool canDown = !isEnd && (int)k < (int)count - 2;
                    bool canInsB = isEnd ? true : (k > 0);
                    bool canInsA = !isEnd;
                    RowResult rr = ListRow(isEnd, canUp, canDown, !isEnd, !isEnd, canInsB, canInsA, sel);
                    if (rr.act != ListAction::None) { pendAct = rr.act; pendK = (int)k; pendInsAfter = rr.insertAfter; }
                    ImGui::PopID();
                }
            }
            ImGui::EndChild();

            // ---- Apply the deferred row action ----
            if (pendAct != ListAction::None && hasOuter && pendK >= 0) {
                uint32_t gf = teGroups[m_throwsWin.extraSel.outer].first, gc = teGroups[m_throwsWin.extraSel.outer].second;
                ParsedThrowExtra nte{}; nte.pick_probability = 1;
                if (ApplyRowAction2Level(this, m_data, m_dirty, m_throwsWin.extraSel.inner, te, gf, gc,
                                         pendAct, pendK, pendInsAfter,
                                         &FixupRef_ThrowExtra, &CountRefs_ThrowExtra, nte, "ThrowExtra",
                                         LiveTouch::ThrowExtra))
                    teGroups = mkTeGroups();
            }
        }
        ImGui::EndChild();

        VSplitter("##te_sp2", &teInnerW, 80.0f, 120.0f);

        // Detail
        ImGui::BeginChild("##te_detail", ImVec2(0.0f, 0.0f), false);
        if (m_throwsWin.extraSel.outer < (int)teGroups.size())
        {
            uint32_t start = teGroups[m_throwsWin.extraSel.outer].first;
            uint32_t idx   = start + (uint32_t)m_throwsWin.extraSel.inner;
            if (idx < (uint32_t)te.size())
            {
                ParsedThrowExtra& tex = m_data.throwExtraBlock[idx];
                const bool isEnd = isTeEnd(tex);
                ImGui::TextDisabled("throw_extra #%u  (block[%u])%s",
                    m_throwsWin.extraSel.inner, idx, isEnd ? "  [END]" : "");
                ImGui::Separator();
                if (BeginPropTable("##tedt"))
                {
                    if (RowU32Edit("##te_prob", ThrowExtraLabel::PickProbability,     tex.pick_probability,       FieldTT::ThrowExtra::PickProbability))     m_dirty = true;
                    if (RowU16Edit("##te_cam",  ThrowExtraLabel::CameraType,          tex.camera_type,            FieldTT::ThrowExtra::CameraType))          m_dirty = true;
                    if (RowU16Edit("##te_lsc",  ThrowExtraLabel::LeftSideCameraData,  tex.left_side_camera_data,  FieldTT::ThrowExtra::LeftSideCameraData))  m_dirty = true;
                    if (RowU16Edit("##te_rsc",  ThrowExtraLabel::RightSideCameraData, tex.right_side_camera_data, FieldTT::ThrowExtra::RightSideCameraData)) m_dirty = true;
                    if (RowU16Edit("##te_rot",  ThrowExtraLabel::AdditionalRotation,  tex.additional_rotation,    FieldTT::ThrowExtra::AdditionalRotation))  m_dirty = true;
                    ImGui::EndTable();
                }
            }
        }
        ImGui::EndChild();
    }
    ImGui::EndChild();

    ImGui::End();
}

// -------------------------------------------------------------
//  Projectiles subwindow
//  Left panel  : projectile list
//  Right panel : detail (hit_condition link, cancel link, u1[36], u2[16])
// -------------------------------------------------------------

// "Go ▶" button drawn like the Properties / Hit Conditions windows' GoButton lambdas.
static float ProjGoButtonWidth()
{
    const ImGuiStyle& sty = ImGui::GetStyle();
    return ImGui::CalcTextSize("Go ").x + ImGui::GetFrameHeight() * 0.38f + sty.FramePadding.x * 2.0f + 4.0f;
}

static bool ProjGoButton(const char* id, bool valid)
{
    const ImGuiStyle& sty = ImGui::GetStyle();
    const float kArrowW = ImGui::GetFrameHeight() * 0.38f;
    const float kBtnW   = ProjGoButtonWidth();
    if (!valid) ImGui::BeginDisabled();
    const float  hh  = ImGui::GetFrameHeight();
    bool clicked     = ImGui::InvisibleButton(id, ImVec2(kBtnW, hh));
    const ImVec2 p0  = ImGui::GetItemRectMin();
    const ImVec2 p1  = ImGui::GetItemRectMax();
    const bool   hov = ImGui::IsItemHovered();
    const bool   act = ImGui::IsItemActive();
    ImDrawList*  dl  = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1,
        ImGui::GetColorU32(act ? ImGuiCol_ButtonActive : hov ? ImGuiCol_ButtonHovered : ImGuiCol_Button),
        sty.FrameRounding);
    dl->AddRect(p0, p1, ImGui::GetColorU32(ImGuiCol_Border), sty.FrameRounding);
    const ImU32  col    = ImGui::GetColorU32(ImGuiCol_Text);
    const char*  txt    = "Go ";
    const ImVec2 txtSz  = ImGui::CalcTextSize(txt);
    const float  startX = p0.x + (kBtnW - (txtSz.x + kArrowW)) * 0.5f;
    const float  midY   = (p0.y + p1.y) * 0.5f;
    const float  arrowH = hh * 0.30f;
    dl->AddText(ImVec2(startX, midY - txtSz.y * 0.5f), col, txt);
    dl->AddTriangleFilled(ImVec2(startX + txtSz.x, midY - arrowH * 0.5f),
                          ImVec2(startX + txtSz.x, midY + arrowH * 0.5f),
                          ImVec2(startX + txtSz.x + kArrowW, midY), col);
    if (!valid) ImGui::EndDisabled();
    return clicked && valid;
}

void MovesetEditorWindow::RenderSubWin_Projectiles()
{
    if (!m_projectileWin.open) return;
    // Bring-to-front: skip one frame so the window re-appears and ImGui auto-focuses it.
    if (m_projectileWin.pendingFocus) { m_projectileWin.pendingFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("Projectiles", 540.0f, 480.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Projectiles##blkwin").c_str(), &m_projectileWin.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    using namespace ProjectileFields;
    auto& block = m_data.projectileBlock;
    float& leftW = SectionW("pj_list", 190.0f);

    ImGui::BeginChild("##pjlist", ImVec2(leftW, 0.0f), true);
    {
        ImGui::TextDisabled("Projectiles (%d)", (int)block.size());
        ImGui::Separator();

        // Same 3-item menu as the property lists (Insert New / Duplicate / Remove); the
        // right-clicked row becomes the selection. Empty-area menu appends (empty list too).
        ListAction outerAct = ListAction::None;
        ImGui::BeginChild("##pjlist_sl", ImVec2(0, 0), false);
        for (int i = 0; i < (int)block.size(); ++i)
        {
            const ParsedProjectile& pj = block[i];
            char lbl[48];
            if (pj.u1[0] == 2081) snprintf(lbl, sizeof(lbl), "#%d  2081 fx%u", i, pj.u1[2]);
            else                  snprintf(lbl, sizeof(lbl), "#%d  %u", i, pj.u1[0]);
            ImGui::PushID(i);
            bool sel = (m_projectileWin.selectedIdx == i);
            if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_None, ImVec2(0, ListRowHeight()))) m_projectileWin.selectedIdx = i;
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) m_projectileWin.selectedIdx = i;
            ListAction a = OuterListContextMenu("Projectile");
            if (a != ListAction::None) outerAct = a;
            if (sel && m_projectileWin.scrollPending)
            {
                ImGui::SetScrollHereY(0.5f);
                m_projectileWin.scrollPending = false;
            }
            ImGui::PopID();
        }
        { ListAction a = OuterListBgMenu("##pjbg", "Projectile"); if (a != ListAction::None) outerAct = a; }
        ImGui::EndChild();

        // ---- Apply: every insert / duplicate / remove shifts the 0x827b references with it
        //      (FixupRef_Projectile); removing a referenced projectile asks first. ----
        const int  cur    = m_projectileWin.selectedIdx;
        const bool hasSel = cur >= 0 && cur < (int)block.size();
        if (outerAct == ListAction::Insert || (hasSel && (outerAct == ListAction::Duplicate || outerAct == ListAction::Remove)))
        {
            const int  rowK     = hasSel ? cur : (block.empty() ? 0 : (int)block.size() - 1);
            const bool insAfter = !block.empty();      // new entry goes after the selection / at the end
            ParsedProjectile np{}; np.hit_condition_idx = 0xFFFFFFFF; np.cancel_idx = 0xFFFFFFFF;
            ApplyRowActionFlat(this, m_data, m_dirty, m_projectileWin.selectedIdx, block, outerAct, rowK, insAfter,
                               &FixupRef_Projectile, &CountRefs_Projectile, &SwapRefs_Projectile,
                               np, "Projectile", LiveTouch::Projectile);
        }
    }
    ImGui::EndChild();

    VSplitter("##pj_sp", &leftW, 90.0f, 220.0f);

    ImGui::BeginChild("##pjdetail", ImVec2(0.0f, 0.0f), false);
    const int selIdx = m_projectileWin.selectedIdx;
    if (selIdx >= 0 && selIdx < (int)block.size())
    {
        ParsedProjectile& p = m_data.projectileBlock[selIdx];
        static constexpr ImVec4 kBlockBg = {0.14f, 0.14f, 0.18f, 1.00f};
        static constexpr ImVec4 kGreen   = {0.55f, 0.85f, 0.55f, 1.0f};
        static constexpr ImVec4 kPink    = {1.00f, 0.50f, 0.65f, 1.0f};
        const ImGuiStyle& sty = ImGui::GetStyle();
        const float btnW = ProjGoButtonWidth();
        auto touched = [&]() { m_dirty = true; QueueLiveTouch(LiveTouch::Projectile, (uint32_t)selIdx); };


        // Cards: same look as the Properties / Hit Conditions windows (bordered, kBlockBg).
        auto beginCard = [&](const char* id) -> bool {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
            return ImGui::BeginChild(id, ImVec2(-1.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        };
        auto endCard = [&]() { ImGui::EndChild(); ImGui::PopStyleColor(); ImGui::Spacing(); };
        auto beginFieldTable = [](const char* id) -> bool {
            if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingFixedFit, ImVec2(-1.0f, 0.0f))) return false;
            ImGui::TableSetupColumn("##l", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("##v", ImGuiTableColumnFlags_WidthStretch);
            return true;
        };

        // ---- Card 1: links (stacked label, input + Go) ----
        auto linkField = [&](const char* lbl, const FieldTooltip& tt, const char* inId, const char* goId,
                             uint32_t& v, bool valid) -> bool {
            ImGui::PushStyleColor(ImGuiCol_Text, valid ? kGreen : kPink);
            ImGui::TextUnformatted(lbl); ShowFieldTooltip(tt);
            ImGui::PopStyleColor();
            ImGui::SetNextItemWidth(-(btnW + sty.ItemSpacing.x));
            int tmp = (v == 0xFFFFFFFF) ? -1 : (int)v;
            if (ImGui::InputInt(inId, &tmp, 0, 0)) { v = (tmp < 0) ? 0xFFFFFFFF : (uint32_t)tmp; touched(); }
            ImGui::SameLine();
            return ProjGoButton(goId, valid);
        };
        if (beginCard("##pj_c1"))
        {
            const bool hcValid = p.hit_condition_idx != 0xFFFFFFFF && p.hit_condition_idx < (uint32_t)m_data.hitConditionBlock.size();
            if (linkField(ProjectileLabel::HitCondition, FieldTT::Projectile::HitCondition, "##pj_hc_idx", "##pj_hc_go",
                          p.hit_condition_idx, hcValid))
            {
                auto grps = ComputeGroups(m_data.hitConditionBlock,
                    +[](const ParsedHitCondition& h)->bool{ return h.requirement_addr == 0; });
                // Select the containing list and the entry in it (same as the cancel Go below).
                for (int gi = 0; gi < (int)grps.size(); ++gi)
                {
                    if (p.hit_condition_idx < grps[gi].first || p.hit_condition_idx >= grps[gi].first + grps[gi].second) continue;
                    m_hitCondWinSel.outer       = gi;
                    m_hitCondWinSel.inner       = (int)(p.hit_condition_idx - grps[gi].first);
                    m_hitCondWinSel.scrollOuter = true;
                    break;
                }
                m_hitCondWinOpen  = true;
                m_hitCondWinFocus = true;
            }
            const bool cValid = p.cancel_idx != 0xFFFFFFFF && p.cancel_idx < (uint32_t)m_data.cancelBlock.size();
            if (linkField(ProjectileLabel::Cancel, FieldTT::Projectile::Cancel, "##pj_c_idx", "##pj_c_go",
                          p.cancel_idx, cValid))
            {
                // Projectile cancels point at an entry inside a cancel list (often not
                // its first item), so select the containing list and the entry in it,
                // the same way the Reference Finder's Go does.
                auto grps = ComputeGroups(m_data.cancelBlock,
                    +[](const ParsedCancel& c)->bool{ return c.command == 0x8000; });
                for (int gi = 0; gi < (int)grps.size(); ++gi)
                {
                    if (p.cancel_idx < grps[gi].first || p.cancel_idx >= grps[gi].first + grps[gi].second) continue;
                    m_cancelsWin.cancelSel.outer       = gi;
                    m_cancelsWin.cancelSel.inner       = (int)(p.cancel_idx - grps[gi].first);
                    m_cancelsWin.cancelSel.scrollOuter = true;
                    break;
                }
                m_cancelsWin.open         = true;
                m_cancelsWin.pendingFocus = true;
                m_cancelsWin.pendingTab   = 0;
            }
        }
        endCard();

        // ---- field rows (label | input), as in the Properties params card ----
        char tipBuf[640];
        auto fieldRow = [&](const Field* f, Arr arr, int idx) {
            uint32_t& v = (arr == Arr::U1) ? p.u1[idx] : p.u2[idx];
            const int off = (arr == Arr::U1) ? idx * 4 : 0xA0 + idx * 4;
            char id[24]; snprintf(id, sizeof(id), "##pj_%c%d", arr == Arr::U1 ? 'a' : 'b', idx);
            char raw[24]; snprintf(raw, sizeof(raw), "%s[%d]  +0x%02X", arr == Arr::U1 ? "u1" : "u2", idx, off);
            snprintf(tipBuf, sizeof(tipBuf), "%s\n%s", raw, f ? f->tip : "Always 0 in observed data.");
            const char* lbl = f ? f->name : raw;
            const bool hex = !f || f->kind == Kind::Hex;
            const bool chg = hex ? RowHexCompact32Edit(id, lbl, v, FieldTooltip{ tipBuf })
                                 : RowU32Edit(id, lbl, v, FieldTooltip{ tipBuf });
            if (chg) touched();
        };
        auto hintRow = [&](const char* hint) {          // green decoded line, like the param labels
            if (!hint) return;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(1);
            ImGui::TextColored(kGreen, "%s", hint);
        };

        // ---- Card 2: projectile fields ----
        if (beginCard("##pj_c2"))
        {
            if (beginFieldTable("##pj_main"))
            {
                for (const Field& f : kFields)
                {
                    if (f.group != Group::Main) continue;
                    fieldRow(&f, f.arr, f.idx);
                    if (f.arr == Arr::U1 && f.idx == 0)  hintRow(TypeHint(p.u1[0]));
                    if (f.arr == Arr::U1 && f.idx == 10 && p.u1[10] >= kLifetimeInfinite) hintRow("infinite (never counts down)");
                }
                ImGui::EndTable();
            }
        }
        endCard();

        // ---- Card 3: reaction blocks {kind, unused, value} per trigger ----
        if (beginCard("##pj_c3"))
        {
            ImGui::TextDisabled("reactions (by trigger)");
            if (beginFieldTable("##pj_react"))
            {
                for (const Field& f : kFields)
                {
                    if (f.group != Group::Reaction) continue;
                    fieldRow(&f, f.arr, f.idx);
                    const size_t n = strlen(f.name);
                    if (n > 5 && strcmp(f.name + n - 5, ".kind") == 0)
                        hintRow(ReactionKindHint(p.u1[f.idx]));
                    else if (n > 6 && strcmp(f.name + n - 6, ".value") == 0 && f.idx >= 2)
                        hintRow(ReactionValueHint(p.u1[f.idx - 2], p.u1[f.idx]));
                }
                ImGui::EndTable();
            }
        }
        endCard();

        // ---- Card 4: other fields (collapsed by default) ----
        if (beginCard("##pj_c4"))
        {
            if (ImGui::TreeNodeEx("other fields##pj_other", ImGuiTreeNodeFlags_SpanAvailWidth))
            {
                if (beginFieldTable("##pj_other_t"))
                {
                    for (const Field& f : kFields)
                        if (f.group == Group::Unknown) fieldRow(&f, f.arr, f.idx);
                    for (int n = 0; n < 36; ++n) if (!Find(Arr::U1, n)) fieldRow(nullptr, Arr::U1, n);
                    for (int n = 0; n < 16; ++n) if (!Find(Arr::U2, n)) fieldRow(nullptr, Arr::U2, n);
                    ImGui::EndTable();
                }
                ImGui::TreePop();
            }
        }
        endCard();
    }
    ImGui::EndChild();

    ImGui::End();
}

// -------------------------------------------------------------
//  Movelist Editor (Tools menu): <folder>/moveset.mvl, the Practice-mode command list.
//  Left : entries (categories highlighted), same Insert / Duplicate / Remove menu as the
//         property lists. Nothing refers to an entry by index, so no fixups are needed.
//  Right: text keys, entry fields, demo (playable + inputs). Saved with File > Save.
// -------------------------------------------------------------

void MovesetEditorWindow::EnsureMvlLoaded()
{
    if (m_mvlTried) return;
    m_mvlTried = true;
    m_mvlDirty = false;
    m_mvlSaveError.clear();
    m_mvl = Mvl::File();
    const std::string p = m_data.folderPath + "\\moveset.mvl";
    if (GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES) { m_mvl.error = "moveset.mvl not found in this moveset folder."; return; }
    m_mvl.Load(p);
}

bool MovesetEditorWindow::SaveMvl()
{
    if (!m_mvlDirty || !m_mvl.loaded) return true;
    std::string err;
    if (!m_mvl.Save(m_data.folderPath + "\\moveset.mvl", err))
    {
        m_mvlSaveError = err;
        return false;
    }
    m_mvlDirty = false;
    m_mvlSaveError.clear();
    return true;
}

// "TEXT_000_MOVELIST_NAME_AML_001" -> "NAME_AML_001" (other prefixes are shown whole)
static std::string MvlShortKey(const std::string& k)
{
    static const char kPfx[] = "TEXT_000_MOVELIST_";
    if (k.rfind(kPfx, 0) == 0) return k.substr(sizeof(kPfx) - 1);
    return k;
}


static bool MvlContainsI(const std::string& hay, const char* needle)
{
    if (!needle[0]) return true;
    auto lower = [](unsigned char c) { return (char)std::tolower(c); };
    std::string h(hay), n(needle);
    std::transform(h.begin(), h.end(), h.begin(), lower);
    std::transform(n.begin(), n.end(), n.begin(), lower);
    return h.find(n) != std::string::npos;
}

// New entry: a plain move row with empty text keys and no demo (vanilla moves look the same
// apart from the keys).
static Mvl::Displayable MvlNewEntry(Mvl::File& f)
{
    Mvl::Displayable d;
    const uint32_t empty = f.InternString("");
    for (int s = 0; s < Mvl::kTextSlots; ++s)
        d.SetTextOff(s, (s == 12 || s == 15) ? Mvl::kNoString : empty);
    d.SetPlayableId(-1);
    d.SetPlayableCount(1);
    d.SetU16(Mvl::kDispKind, 0);         // move
    d.SetU16(Mvl::kDispDemoMode, 1);     // as on vanilla move rows
    memset(d.raw + Mvl::kDispCharTable, 0xFF, 256);
    return d;
}

// ---- Movelist Editor sections: the game finds each list by its row kind (+0x48); category
//      rows (kind 8) belong to the section of the row after them. Kind-0 rows after the first
//      combo sample are not part of the in-game move list, so they go to "Other".
enum MvlSection { kMvlSecMoves, kMvlSecCombos, kMvlSecKey, kMvlSecSpecial, kMvlSecPractice, kMvlSecOther, kMvlSecCount };
static const char* const kMvlSecNames[kMvlSecCount] = { "Move List", "Combos", "Key Moves", "Special Style", "Practice", "Other" };
static const char* const kMvlSecTips[kMvlSecCount] = {
    "Kind 0 rows before the combo samples: the in-game Move List.",
    "Kind 0xA rows: combo samples (damage / difficulty shown in game).",
    "Kind 0x10 rows: key moves (MOVELIST_MAIN_* keys, list mode 2).",
    "Kind 0x14 rows: Special Style list (SPLIST_* commands, list mode 3).",
    "Kind 0x12 / 0x13 rows: practice lists (TEXT_000_UI_PRACTICE_* keys).",
    "Per-character tables (0xE), indexed list (0xF), assist key data (0x11), throws (0x15),\nkind-0 rows after the combos and unknown kinds.",
};
static const uint16_t kMvlSecBaseKind[kMvlSecCount] = { 0x0, 0xA, 0x10, 0x14, 0x12, 0x0 };

static std::vector<int> MvlSections(const std::vector<Mvl::Displayable>& ents)
{
    const int n = (int)ents.size();
    std::vector<int> sec(n, kMvlSecOther);
    bool afterCombos = false;
    for (int i = 0; i < n; ++i)
    {
        const uint16_t k = ents[i].Kind();
        if (k == 0xA) afterCombos = true;
        switch (k)
        {
        case 0x0:  sec[i] = afterCombos ? kMvlSecOther : kMvlSecMoves; break;
        case 0xA:  sec[i] = kMvlSecCombos;   break;
        case 0x10: sec[i] = kMvlSecKey;      break;
        case 0x14: sec[i] = kMvlSecSpecial;  break;
        case 0x12: case 0x13: sec[i] = kMvlSecPractice; break;
        default:   sec[i] = kMvlSecOther;    break;
        }
    }
    int next = kMvlSecOther;
    for (int i = n - 1; i >= 0; --i)
    {
        if (ents[i].IsCategory()) sec[i] = next;
        else next = sec[i];
    }
    return sec;
}

// Readable name of a row: JP name, else the short key.
static std::string MvlRowTitle(const Mvl::File& f, const Mvl::Displayable& e)
{
    const bool cat = e.IsCategory();
    std::string jp = f.Text(e.TextOff(cat ? 14 : 13));
    if (!jp.empty()) return jp;
    std::string key = f.Text(e.TextOff(cat ? 1 : 0));
    return key.empty() ? std::string(cat ? "(category)" : "(no name)") : MvlShortKey(key);
}

void MovesetEditorWindow::RenderSubWin_Movelist()
{
    if (!m_mvlWin.open) return;
    if (m_mvlWin.pendingFocus) { m_mvlWin.pendingFocus = false; return; }
    EnsureMvlLoaded();

    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("Movelist", 900.0f, 640.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Movelist Editor##blkwin").c_str(), &m_mvlWin.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    static constexpr ImVec4 kBlockBg = {0.14f, 0.14f, 0.18f, 1.00f};
    static constexpr ImVec4 kGreen   = {0.55f, 0.85f, 0.55f, 1.0f};
    static constexpr ImVec4 kCatCol  = {0.55f, 0.75f, 1.00f, 1.0f};
    static constexpr ImVec4 kWarn    = {1.00f, 0.75f, 0.35f, 1.0f};
    static constexpr ImVec4 kErr     = {1.00f, 0.40f, 0.40f, 1.0f};

    if (!m_mvl.loaded)
    {
        ImGui::TextColored(kErr, "%s", m_mvl.error.empty() ? "moveset.mvl could not be read." : m_mvl.error.c_str());
        if (ImGui::Button("Retry")) m_mvlTried = false;
        ImGui::End();
        return;
    }

    auto touched = [&]() { m_mvlDirty = true; m_dirty = true; };
    auto& ents = m_mvl.displayables;

    // ---- status line ----
    ImGui::TextDisabled("moveset.mvl   %d entries   %d demos   %d inputs",
                        (int)ents.size(), (int)m_mvl.playables.size(), (int)m_mvl.inputs.size());
    if (m_mvlDirty) { ImGui::SameLine(); ImGui::TextColored(kWarn, "  unsaved (File > Save)"); }
    if (!m_mvlSaveError.empty()) { ImGui::SameLine(); ImGui::TextColored(kErr, "  save failed: %s", m_mvlSaveError.c_str()); }
    {
        const char* lbl = "Reload";
        const float w = ImGui::CalcTextSize(lbl).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SameLine(ImGui::GetContentRegionMax().x - w);
        ImGui::BeginDisabled(m_mvlDirty);
        if (ImGui::SmallButton(lbl)) m_mvlTried = false;
        ImGui::EndDisabled();
        ImGui::SetItemTooltip(m_mvlDirty ? "Save or discard the edits first." : "Read moveset.mvl from disk again.");
    }
    ImGui::Separator();

    // =========================================================
    //  Top: section tabs.  Below: rows of that section | fields
    // =========================================================
    // Section tabs span the whole window; the list | fields split sits under them.
    const std::vector<int> secOf = MvlSections(ents);
    // After a kind change the row may have moved to another section: follow it.
    int forceSec = -1;
    if (m_mvlWin.followSel)
    {
        m_mvlWin.followSel = false;
        const int cur = m_mvlWin.selectedIdx;
        if (cur >= 0 && cur < (int)ents.size() && secOf[cur] != m_mvlWin.section)
        { forceSec = secOf[cur]; m_mvlWin.section = forceSec; m_mvlWin.scrollPending = true; }
    }
    // Tabs share the full row equally (tab items honor SetNextItemWidth).
    const float tabW = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemInnerSpacing.x * (kMvlSecCount - 1)) / kMvlSecCount;
    if (ImGui::BeginTabBar("##mvl_sec", ImGuiTabBarFlags_FittingPolicyShrink))
    {
        for (int sct = 0; sct < kMvlSecCount; ++sct)
        {
            int n = 0;
            for (int v : secOf) if (v == sct) ++n;
            char tl[48]; snprintf(tl, sizeof(tl), "%s (%d)###mvls%d", kMvlSecNames[sct], n, sct);
            ImGui::SetNextItemWidth(tabW);
            if (ImGui::BeginTabItem(tl, nullptr, forceSec == sct ? ImGuiTabItemFlags_SetSelected : 0))
            {
                // (skipped on the frame a section is forced: the old tab still reports active)
                if (forceSec < 0 && m_mvlWin.section != sct)
                {
                    m_mvlWin.section = sct;
                    // keep the selection inside the visible section
                    const int cur = m_mvlWin.selectedIdx;
                    if (cur < 0 || cur >= (int)ents.size() || secOf[cur] != sct)
                    {
                        m_mvlWin.selectedIdx = -1;
                        for (int i = 0; i < (int)ents.size(); ++i)
                            if (secOf[i] == sct && !ents[i].IsCategory()) { m_mvlWin.selectedIdx = i; break; }
                        m_mvlWin.scrollPending = true;
                    }
                }
                ImGui::EndTabItem();
            }
            ImGui::SetItemTooltip("%s", kMvlSecTips[sct]);
        }
        ImGui::EndTabBar();
    }

    float& leftW = SectionW("mvl_list", 300.0f);
    ImGui::BeginChild("##mvllist", ImVec2(leftW, 0.0f), true);
    {
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##mvl_filter", "filter (key / text)", m_mvlWin.filter, sizeof(m_mvlWin.filter));
        ImGui::Separator();

        const int curSec = m_mvlWin.section;
        ListAction act = ListAction::None;
        ImGui::BeginChild("##mvllist_sl", ImVec2(0, 0), false);
        for (int i = 0; i < (int)ents.size(); ++i)
        {
            if (secOf[i] != curSec) continue;
            const Mvl::Displayable& e = ents[i];
            const bool cat = e.IsCategory();
            const std::string key = m_mvl.Text(e.TextOff(cat ? 1 : 0));
            const std::string jp  = m_mvl.Text(e.TextOff(cat ? 14 : 13));
            if (m_mvlWin.filter[0] && !MvlContainsI(key, m_mvlWin.filter) && !MvlContainsI(jp, m_mvlWin.filter)
                && !MvlContainsI(m_mvl.Text(e.TextOff(1)), m_mvlWin.filter))
                continue;

            std::string lbl;
            if (cat) lbl = MvlRowTitle(m_mvl, e);
            else
            {
                lbl = "#" + std::to_string(i) + "  ";
                lbl += key.empty() ? std::string("(no name key)") : MvlShortKey(key);
                if (!jp.empty()) lbl += "   " + jp;
                // rows of the Other section carry their kind so the mixed lists stay readable
                if (curSec == kMvlSecOther)
                {
                    const char* kn = Mvl::KindName(e.Kind());
                    char kb[40];
                    if (kn) snprintf(kb, sizeof(kb), "  <%s>", kn); else snprintf(kb, sizeof(kb), "  <kind 0x%X>", (unsigned)e.Kind());
                    lbl += kb;
                }
            }

            ImGui::PushID(i);
            const bool sel = (m_mvlWin.selectedIdx == i);
            if (cat)
            {
                // category = section heading: tinted full-width row, rows below indented
                ImGui::PushStyleColor(ImGuiCol_Header, sel ? ImVec4(0.26f, 0.36f, 0.55f, 1.0f) : ImVec4(0.18f, 0.22f, 0.32f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, kCatCol);
                if (ImGui::Selectable(lbl.c_str(), true, ImGuiSelectableFlags_None, ImVec2(0, ListRowHeight()))) m_mvlWin.selectedIdx = i;
                ImGui::PopStyleColor(2);
            }
            else
            {
                ImGui::Indent(10.0f);
                if (ImGui::Selectable(lbl.c_str(), sel, ImGuiSelectableFlags_None, ImVec2(0, ListRowHeight()))) m_mvlWin.selectedIdx = i;
                ImGui::Unindent(10.0f);
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) m_mvlWin.selectedIdx = i;
            { ListAction a = OuterListContextMenu("Entry"); if (a != ListAction::None) act = a; }
            if (sel && m_mvlWin.scrollPending) { ImGui::SetScrollHereY(0.5f); m_mvlWin.scrollPending = false; }
            ImGui::PopID();
        }
        { ListAction a = OuterListBgMenu("##mvlbg", "Entry"); if (a != ListAction::None) act = a; }
        ImGui::EndChild();

        // ---- apply (nothing refers to a row by index, so no fixups) ----
        const int  cur    = m_mvlWin.selectedIdx;
        const bool hasSel = cur >= 0 && cur < (int)ents.size() && secOf[cur] == curSec;
        if (act == ListAction::Insert)
        {
            // New row goes after the selection (or after the section's last row) and takes the
            // section's kind, so it lands in the list it was added to.
            int at = -1;
            if (hasSel) at = cur + 1;
            else { for (int i = 0; i < (int)ents.size(); ++i) if (secOf[i] == curSec) at = i + 1; }
            if (at < 0) at = (int)ents.size();
            Mvl::Displayable d = MvlNewEntry(m_mvl);
            uint16_t kind = kMvlSecBaseKind[curSec];
            if (hasSel && !ents[cur].IsCategory()) kind = ents[cur].Kind();
            d.SetU16(Mvl::kDispKind, kind);
            m_mvl.InsertDisplayable(at, d);
            m_mvlWin.selectedIdx = at; m_mvlWin.scrollPending = true; touched();
        }
        else if (act == ListAction::Duplicate && hasSel)
        {
            const Mvl::Displayable copy = ents[cur];      // shares the demos; "Make unique" splits them
            m_mvl.InsertDisplayable(cur + 1, copy);
            m_mvlWin.selectedIdx = cur + 1; m_mvlWin.scrollPending = true; touched();
        }
        else if (act == ListAction::Remove && hasSel)
        {
            m_mvl.RemoveDisplayable(cur);                  // its demos stay (unused demos are harmless)
            const std::vector<int> after = MvlSections(ents);
            int next = -1;
            for (int i = (std::min)(cur, (int)ents.size() - 1); i >= 0; --i)
                if (after[i] == curSec) { next = i; break; }
            m_mvlWin.selectedIdx = next; touched();
        }
    }
    ImGui::EndChild();
    VSplitter("##mvl_sp", &leftW, 160.0f, 320.0f);

    // =========================================================
    //  Right: detail
    // =========================================================
    ImGui::BeginChild("##mvldetail", ImVec2(0.0f, 0.0f), false);
    const int sel = m_mvlWin.selectedIdx;
    if (sel >= 0 && sel < (int)ents.size())
    {
        Mvl::Displayable& e = ents[sel];

        auto beginCard = [&](const char* id) -> bool {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kBlockBg);
            return ImGui::BeginChild(id, ImVec2(-1.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        };
        auto endCard = [&]() { ImGui::EndChild(); ImGui::PopStyleColor(); ImGui::Spacing(); };
        auto beginFieldTable = [](const char* id) -> bool {
            if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingFixedFit, ImVec2(-1.0f, 0.0f))) return false;
            ImGui::TableSetupColumn("##l", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("##v", ImGuiTableColumnFlags_WidthStretch);
            return true;
        };
        auto hintRow = [&](const char* hint) {
            if (!hint) return;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(1);
            ImGui::TextColored(kGreen, "%s", hint);
        };

        // ---- text slot row: edits intern the string (existing offset or appended) ----
        auto textRow = [&](int slot, const char* lbl, const char* tip) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", lbl); ShowFieldTooltip(FieldTooltip{ tip });
            ImGui::TableSetColumnIndex(1);
            const uint32_t off = e.TextOff(slot);
            const std::string cur = m_mvl.Text(off);
            char buf[512]; snprintf(buf, sizeof(buf), "%s", cur.c_str());
            char id[24]; snprintf(id, sizeof(id), "##mvl_t%d", slot);
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint(id, off == Mvl::kNoString ? "(none)" : "", buf, sizeof(buf));
            if (ImGui::IsItemDeactivatedAfterEdit() && (cur != buf || off == Mvl::kNoString))
            {
                const uint32_t nOff = m_mvl.InternString(buf);
                e.SetTextOff(slot, nOff);
                // The per-layout command slots (4..11) normally repeat the command key: keep
                // the ones that matched the old key in step.
                if (slot == 1)
                    for (int s = 4; s <= 11; ++s)
                        if (e.TextOff(s) == off) e.SetTextOff(s, nOff);
                touched();
            }
        };

        // ---- Card 0: header (what this row is, at a glance) ----
        if (beginCard("##mvl_c0"))
        {
            if (g_fontBold) ImGui::PushFont(g_fontBold);
            ImGui::TextUnformatted(MvlRowTitle(m_mvl, e).c_str());
            if (g_fontBold) ImGui::PopFont();
            const char* kn = Mvl::KindName(e.Kind());
            char kb[48];
            if (kn) snprintf(kb, sizeof(kb), "%s", kn); else snprintf(kb, sizeof(kb), "kind 0x%X", (unsigned)e.Kind());
            ImGui::TextDisabled("#%d   %s", sel, kb);
            if (e.PlayableId() >= 0)
            {
                ImGui::SameLine();
                const int c = (std::max)(1, e.PlayableCount());
                if (c > 1) ImGui::TextDisabled("   demos #%d-#%d", e.PlayableId(), e.PlayableId() + c - 1);
                else       ImGui::TextDisabled("   demo #%d", e.PlayableId());
            }
            // chips for the flag bytes that are set
            struct Chip { size_t off; const char* name; };
            static const Chip kChips[] = {
                { 0x14C, "icon 1" }, { 0x14F, "icon 2" }, { 0x14D, "icon 3" }, { 0x150, "icon 4" }, { 0x154, "icon 5" },
            };
            bool first = true;
            for (const Chip& c : kChips)
            {
                if (!e.raw[c.off]) continue;
                if (!first) ImGui::SameLine();
                first = false;
                ImGui::TextColored(kGreen, "[%s: %d]", c.name, e.raw[c.off]);
            }
            if (e.raw[Mvl::kDispDamage])
            {
                if (!first) ImGui::SameLine();
                ImGui::TextColored(kGreen, "[damage %d]", e.raw[Mvl::kDispDamage]);
            }
        }
        endCard();

        // ---- Card 1: text ----
        if (beginCard("##mvl_c1"))
        {
            ImGui::TextDisabled("text (GTB keys)");
            if (beginFieldTable("##mvl_text"))
            {
                textRow(0,  "name key",    "GTB text key of the move name, e.g. TEXT_000_MOVELIST_NAME_AML_001.\n[data] slot 0 (+0x00).");
                textRow(1,  "command key", "GTB text key of the command shown under the name.\nSlots 4-11 normally repeat it; editing here updates the ones that matched.\n[data] slot 1 (+0x04).");
                textRow(2,  "name 2 key",  "Second name key (NAME2_...). Empty in many entries.\n[data] slot 2 (+0x08).");
                textRow(3,  "remarks key", "GTB text key of the remarks line (REMARKS_...).\n[data] slot 3 (+0x0C).");
                textRow(13, "JP name",     "Developers' Japanese name kept in the file.\nThe game shows the GTB text of the keys above.\n[data] slot 13 (+0x34).");
                textRow(14, "JP text",     "Developers' Japanese command / description text.\n[data] slot 14 (+0x38).");
                ImGui::EndTable();
            }
            if (ImGui::TreeNodeEx("other text slots##mvl_tother", ImGuiTreeNodeFlags_SpanAvailWidth))
            {
                if (beginFieldTable("##mvl_text2"))
                {
                    static const char* kLbl[8] = { "command [4]", "command [5]", "command [6]", "command [7]",
                                                   "command [8]", "command [9]", "command [10]", "command [11]" };
                    for (int s = 4; s <= 11; ++s)
                        textRow(s, kLbl[s - 4], "Command key copy (one per controller layout / language?).\n[data] Equal to slot 1 in vanilla entries.");
                    textRow(12, "slot 12", "[data] None in most entries.");
                    textRow(15, "slot 15", "[data] None in most entries.");
                    ImGui::EndTable();
                }
                ImGui::TreePop();
            }
        }
        endCard();

        // ---- Card 2: properties ----
        if (beginCard("##mvl_c2"))
        {
            if (beginFieldTable("##mvl_entry"))
            {
                // kind as a named combo (raw value kept for unknown kinds)
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("kind");
                ShowFieldTooltip(FieldTooltip{
                    "[code] Row kind (+0x48, u16): which list the row belongs to. The game finds each list\n"
                    "by scanning for its kind; category rows (8) right before a section belong to it.\n"
                    "Changing it moves the row to another section tab." });
                ImGui::TableSetColumnIndex(1);
                {
                    static const uint16_t kKinds[] = { 0x0, 0x8, 0xA, 0xE, 0xF, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15 };
                    const uint16_t kind = e.Kind();
                    char prev[64];
                    const char* kn = Mvl::KindName(kind);
                    if (kn) snprintf(prev, sizeof(prev), "0x%X  %s", (unsigned)kind, kn);
                    else    snprintf(prev, sizeof(prev), "0x%X  (unknown)", (unsigned)kind);
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::BeginCombo("##mvl_kind", prev))
                    {
                        for (uint16_t k : kKinds)
                        {
                            char it[64]; snprintf(it, sizeof(it), "0x%X  %s", (unsigned)k, Mvl::KindName(k));
                            if (ImGui::Selectable(it, k == kind)) { e.SetU16(Mvl::kDispKind, k); m_mvlWin.followSel = true; touched(); }
                        }
                        ImGui::EndCombo();
                    }
                }

                uint16_t mode = e.U16(Mvl::kDispDemoMode);
                if (RowU16Edit("##mvl_mode", "demo mode", mode, FieldTooltip{
                        "[code] +0x4A (u16). 2 or 4: one of the row's demos is picked at random (sub_14190FAD0).\n"
                        "3 / 4: extra checks in the demo loop (sub_14190D900).\n"
                        "[data] 1 on vanilla move rows, 0 on most others, 3 on some." }))
                { e.SetU16(Mvl::kDispDemoMode, mode); touched(); }
                if (mode == 2 || mode == 4) hintRow("random demo");
                ImGui::EndTable();
            }

            // flag bytes, two per line
            struct BF { size_t off; const char* lbl; const char* tip; };
            static const BF kBF[] = {
                { 0x14C, "icon 1",       "[code] +0x14C, icon filter 1 (row shown when non-zero).\n[data] Values 1-5. Power-crush-like moves (Heat Burst, 'effective vs high/mid attacks')." },
                { 0x14F, "icon 2",       "[code] +0x14F, icon filter 2.\n[data] Values 1-4. 'Effective vs sidestep' (homing), throws." },
                { 0x14D, "icon 3",       "[code] +0x14D, icon filter 3.\n[data] Values 1-5. Low parries, combo starters." },
                { 0x150, "icon 4",       "[code] +0x150, icon filter 4.\n[data] Values 1-5. Heat activation (Heat Engagers)." },
                { 0x154, "icon 5",       "[code] +0x154, icon filter 5.\n[data] Rare; Rage Arts and a few others." },
                { 0x14E, "+0x14E",       "[data] Values 1-5. Low parries, combo starters. Not used by the icon filter." },
                { 0x151, "damage",       "[code] +0x151. Shown as $damage on combo-sample rows (sub_145E70B50).\n[data] Also set on most move rows (10, 12, 15, 20 ...)." },
                { 0x152, "group key",    "[code] +0x152. Key the lookups search for: combo-sample category id,\nper-character table index, indexed-list id (sub_141907970 / sub_141907DF0)." },
                { 0x156, "filter block", "[code] +0x156. Non-zero: the row never matches an icon filter.\n[data] Values 1-3 on some move rows." },
                { 0x155, "+0x155",       "[code] Read by sub_1419104D0.\n[data] Per-character table and indexed-list rows." },
                { 0x153, "+0x153",       "[data] Only on per-character table rows (1 / 3)." },
            };
            if (ImGui::BeginTable("##mvl_flags", 4, ImGuiTableFlags_SizingFixedFit, ImVec2(-1.0f, 0.0f)))
            {
                ImGui::TableSetupColumn("##l1", ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableSetupColumn("##v1", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("##l2", ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableSetupColumn("##v2", ImGuiTableColumnFlags_WidthStretch);
                for (int k = 0; k < (int)(sizeof(kBF) / sizeof(kBF[0])); ++k)
                {
                    const BF& f = kBF[k];
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    if (e.raw[f.off]) ImGui::TextUnformatted(f.lbl); else ImGui::TextDisabled("%s", f.lbl);
                    ShowFieldTooltip(FieldTooltip{ f.tip });
                    ImGui::TableNextColumn();
                    int v = e.raw[f.off];
                    char id[24]; snprintf(id, sizeof(id), "##mvl_b%zx", f.off);
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::InputInt(id, &v, 0, 0)) { e.raw[f.off] = (uint8_t)(std::max)(0, (std::min)(v, 255)); touched(); }
                }
                ImGui::EndTable();
            }

            if (e.HasCharTable() && ImGui::TreeNodeEx("per-character table##mvl_ct", ImGuiTreeNodeFlags_SpanAvailWidth))
            {
                ImGui::TextDisabled("+0x4C int16[128] by character id (90 / 91 = special forms); meaning unknown");
                ImGui::SetItemTooltip("[code] sub_141907AD0: value = table[character id]; the row is found by its group key.");
                if (ImGui::BeginTable("##mvl_ct_t", 6, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerV))
                {
                    for (int k = 0; k < 128; ++k)
                    {
                        const size_t off = Mvl::kDispCharTable + (size_t)k * 2;
                        const int16_t v = (int16_t)e.U16(off);
                        if (v == -1 && k > 0 && (int16_t)e.U16(off - 2) == -1) continue;
                        ImGui::TableNextColumn();
                        ImGui::PushID(k);
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextDisabled("%3d", k); ImGui::SameLine();
                        int t = v;
                        ImGui::SetNextItemWidth(ImGui::CalcTextSize("-00000").x + ImGui::GetStyle().FramePadding.x * 2.0f);
                        if (ImGui::InputInt("##v", &t, 0, 0)) { e.SetU16(off, (uint16_t)(int16_t)(std::max)(-32768, (std::min)(t, 32767))); touched(); }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                ImGui::TreePop();
            }
            if (ImGui::TreeNodeEx("other fields##mvl_other", ImGuiTreeNodeFlags_SpanAvailWidth))
            {
                if (beginFieldTable("##mvl_other_t"))
                {
                    uint32_t u40 = e.U32(0x40);
                    if (RowU32Edit("##mvl_u40", "+0x40", u40, FieldTooltip{ "[data] 0 in almost every entry." }))
                    { e.SetU32(0x40, u40); touched(); }
                    ImGui::EndTable();
                }
                ImGui::TreePop();
            }
        }
        endCard();

        // ---- Card 3: demos (consecutive playables from +0x44, count at +0x46) ----
        if (beginCard("##mvl_c3"))
        {
            int first = e.PlayableId();
            int count = e.PlayableCount();
            if (beginFieldTable("##mvl_demo_hdr"))
            {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("first demo");
                ShowFieldTooltip(FieldTooltip{ "[code] +0x44 (int16): first playable; -1 = none." });
                ImGui::TableSetColumnIndex(1);
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::InputInt("##mvl_pid", &first, 0, 0))
                { first = (std::max)(-1, (std::min)(first, (int)m_mvl.playables.size() - 1)); e.SetPlayableId((int16_t)first); m_mvlWin.demoSel = 0; touched(); }
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("demo count");
                ShowFieldTooltip(FieldTooltip{ "[code] +0x46 (int16): number of consecutive playables this row uses.\nWith demo mode 2 / 4 one is picked at random.\n[data] 1 almost always, 2 on a few rows." });
                ImGui::TableSetColumnIndex(1);
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::InputInt("##mvl_pcnt", &count, 0, 0))
                { count = (std::max)(0, (std::min)(count, 16)); e.SetPlayableCount(count); touched(); }
                ImGui::EndTable();
            }
            first = e.PlayableId();
            count = (std::max)(1, e.PlayableCount());
            const bool valid = first >= 0 && first + count <= (int)m_mvl.playables.size();
            if (first < 0 || !valid)
            {
                ImGui::TextDisabled(first < 0 ? "No demo." : "Demo range is out of bounds.");
                if (first < 0 && !e.IsCategory())
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Add demo"))
                    { e.SetPlayableId((int16_t)m_mvl.AddBlankPlayable()); e.SetPlayableCount(1); m_mvlWin.demoSel = 0; touched(); }
                }
            }
            else
            {
                // shared check over the whole range
                int maxRefs = 0;
                for (int k = 0; k < count; ++k) maxRefs = (std::max)(maxRefs, m_mvl.PlayableRefCount(first + k));
                if (maxRefs > 1)
                {
                    ImGui::TextColored(kWarn, "shared by %d entries", maxRefs);
                    ImGui::SetItemTooltip("Edits here change every entry that uses these demos.");
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Make unique"))
                    { e.SetPlayableId((int16_t)m_mvl.AddPlayableCopy(first, count)); touched(); }
                    first = e.PlayableId();
                }
                if (count > 1)
                {
                    if (m_mvlWin.demoSel >= count) m_mvlWin.demoSel = 0;
                    for (int k = 0; k < count; ++k)
                    {
                        char lb[24]; snprintf(lb, sizeof(lb), "demo #%d##dv%d", first + k, k);
                        if (k) ImGui::SameLine();
                        if (ImGui::RadioButton(lb, m_mvlWin.demoSel == k)) m_mvlWin.demoSel = k;
                    }
                }
                else m_mvlWin.demoSel = 0;
                const int pidSel = first + m_mvlWin.demoSel;
                if (count == 1) ImGui::TextDisabled("demo #%d", pidSel);

                Mvl::Playable& pl = m_mvl.playables[pidSel];
                if (beginFieldTable("##mvl_play"))
                {
                    struct PF { size_t off; const char* lbl; const char* tip; };
                    static const PF kPF[] = {
                        { 0x00, "p2_action",   "[T7 name, TKMovesets2] Dummy (P2) action.\n[data] 0 in most demos; +0x00" },
                        { 0x02, "distance",    "[T7 name, TKMovesets2] Starting distance.\n[data] 1800 in most demos; +0x02" },
                        { 0x04, "p2_rotation", "[T7 name, TKMovesets2] Dummy rotation.\n[data] +0x04" },
                        { 0x06, "+0x06",       "[code] 10: the demo loop checks the player's current move against three system moves.\n[data] 0 / 2 / others." },
                        { 0x08, "+0x08",       "[data] Unknown (0 / 5 / 10 / 30 ...)." },
                        { 0x0A, "+0x0A",       "[code] Non-zero: the demo first forces the system move sTRN_L00B (sub_14190D900).\n[data] 0 or 1." },
                        { 0x0C, "+0x0C",       "[data] Always 0 in vanilla." },
                        { 0x14, "has_rage",    "[T7 name, TKMovesets2] Starts with Rage.\n[data] 0 or 1; +0x14" },
                        { 0x16, "+0x16",       "[code] Byte +0x17 bit 0: 60-frame lead-in before the inputs instead of 30.\n[data] 0 / 0x100 / 0x200 / 0x300." },
                    };
                    for (const PF& f : kPF)
                    {
                        uint16_t v = pl.U16(f.off);
                        char id[24]; snprintf(id, sizeof(id), "##mvl_pf%zx", f.off);
                        if (RowU16Edit(id, f.lbl, v, FieldTooltip{ f.tip })) { pl.SetU16(f.off, v); touched(); }
                    }
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("inputs");
                    ImGui::TableSetColumnIndex(1); ImGui::TextDisabled("%u from #%u", pl.InputCount(), pl.InputStart());
                    ImGui::EndTable();
                }

                // inputs table: one row per input, direction / button bits as checkboxes
                ImGui::Spacing();
                ListAction inAct = ListAction::None; int inK = -1;
                const int cnt   = pl.InputCount();
                const int start = (int)pl.InputStart();
                // sequence preview: "D/F+1 3f > N 10f > ...", total frames
                {
                    std::string seq; int total = 0;
                    for (int k = 0; k < cnt && start + k < (int)m_mvl.inputs.size(); ++k)
                    {
                        const Mvl::Input& in = m_mvl.inputs[start + k];
                        if (!seq.empty()) seq += "  >  ";
                        seq += Mvl::InputLabel(in) + " " + std::to_string(in.frames) + "f";
                        total += in.frames;
                    }
                    if (!seq.empty())
                    {
                        ImGui::TextDisabled("sequence (%d frames):", total);
                        ImGui::PushTextWrapPos(0.0f);
                        ImGui::TextColored(kGreen, "%s", seq.c_str());
                        ImGui::PopTextWrapPos();
                    }
                }
                const ImGuiTableFlags tf = ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV;
                if (ImGui::BeginTable("##mvl_inputs", 12, tf, ImVec2(-1.0f, 0.0f)))
                {
                    ImGui::TableSetupColumn("#");
                    ImGui::TableSetupColumn("input", ImGuiTableColumnFlags_WidthStretch);
                    static const char* kDirH[4] = { "U", "F", "D", "B" };
                    static const char* kBtnH[4] = { "1", "2", "3", "4" };
                    for (auto* h : kDirH) ImGui::TableSetupColumn(h);
                    for (auto* h : kBtnH) ImGui::TableSetupColumn(h);
                    ImGui::TableSetupColumn("frames");
                    ImGui::TableSetupColumn("hl");
                    ImGui::TableHeadersRow();

                    // button column -> bit (0x10 2, 0x20 4, 0x40 3, 0x80 1)
                    static const uint8_t kBtnBit[4] = { 0x80, 0x10, 0x40, 0x20 };
                    for (int k = 0; k < cnt && start + k < (int)m_mvl.inputs.size(); ++k)
                    {
                        Mvl::Input& in = m_mvl.inputs[start + k];
                        ImGui::PushID(k);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        // Row-wide item only for the right-click menu: as tall as the checkboxes
                        // (a text-height selectable left a half-covered strip) and a faint hover tint.
                        char rl[16]; snprintf(rl, sizeof(rl), "%d", k);
                        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(1.f, 1.f, 1.f, 0.05f));
                        ImGui::PushStyleColor(ImGuiCol_HeaderActive,  ImVec4(1.f, 1.f, 1.f, 0.08f));
                        ImGui::Selectable(rl, false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                          ImVec2(0.0f, ImGui::GetFrameHeight()));
                        ImGui::PopStyleColor(2);
                        { ListAction a = OuterListContextMenu("Input"); if (a != ListAction::None) { inAct = a; inK = k; } }
                        ImGui::TableSetColumnIndex(1);
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(Mvl::InputLabel(in).c_str());
                        for (int b = 0; b < 4; ++b)
                        {
                            ImGui::TableSetColumnIndex(2 + b);
                            bool on = (in.directions & (0x10 << b)) != 0;
                            char cid[12]; snprintf(cid, sizeof(cid), "##d%d", b);
                            if (ImGui::Checkbox(cid, &on)) { in.directions ^= (uint8_t)(0x10 << b); touched(); }
                        }
                        for (int b = 0; b < 4; ++b)
                        {
                            ImGui::TableSetColumnIndex(6 + b);
                            bool on = (in.buttons & kBtnBit[b]) != 0;
                            char cid[12]; snprintf(cid, sizeof(cid), "##b%d", b);
                            if (ImGui::Checkbox(cid, &on)) { in.buttons ^= kBtnBit[b]; touched(); }
                        }
                        ImGui::TableSetColumnIndex(10);
                        {
                            int v = in.frames;
                            ImGui::SetNextItemWidth(ImGui::CalcTextSize("0000").x + ImGui::GetStyle().FramePadding.x * 2.0f);
                            if (ImGui::InputInt("##fr", &v, 0, 0)) { in.frames = (uint8_t)(std::max)(0, (std::min)(v, 255)); touched(); }
                            ImGui::SetItemTooltip("[code] Frames the input is held (the demo loop counts it down, sub_14190D900).");
                        }
                        ImGui::TableSetColumnIndex(11);
                        {
                            int v = in.highlight;
                            ImGui::SetNextItemWidth(ImGui::CalcTextSize("000").x + ImGui::GetStyle().FramePadding.x * 2.0f);
                            if (ImGui::InputInt("##hl", &v, 0, 0)) { in.highlight = (uint8_t)(std::max)(0, (std::min)(v, 255)); touched(); }
                            ImGui::SetItemTooltip("[T7 name] trigger_highlight.\n[data] 0, 1 or 2.");
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                if (cnt == 0) ImGui::TextDisabled("No inputs. Right-click here to add one.");
                // Empty-area menu appends an input (works for an empty demo too)
                if (ImGui::BeginPopupContextWindow("##mvl_inbg", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
                {
                    if (ImGui::MenuItem("Insert New Input")) { inAct = ListAction::Insert; inK = cnt - 1; }
                    ImGui::EndPopup();
                }

                if (inAct == ListAction::Insert)
                { m_mvl.InsertInput(pidSel, inK + 1, Mvl::Input{}); touched(); }
                else if (inAct == ListAction::Duplicate && inK >= 0)
                { const Mvl::Input copy = m_mvl.inputs[start + inK]; m_mvl.InsertInput(pidSel, inK + 1, copy); touched(); }
                else if (inAct == ListAction::Remove && inK >= 0)
                { m_mvl.RemoveInput(pidSel, inK); touched(); }
            }
        }
        endCard();
    }
    ImGui::EndChild();

    ImGui::End();
}

// -------------------------------------------------------------
//  Input Sequences subwindow
//  Pane 1 : sequence list
//  Pane 2 : sequence header (input_window_frames; input_amount read-only)
//  Pane 3 : inputs for selected sequence (command + direction/button)
// -------------------------------------------------------------

// After inserting one input at inputBlock[ipos], bump input_start_idx of every
// OTHER sequence at/after ipos. The sequence that received the insert (owner) is
// skipped: it manages its own start_idx at the call site, so shifting it here would
// desync the pointer from its own inputs (past crash: adding to a new list).
static void ShiftInputStartRefs(MotbinData& d, const ParsedInputSequence& owner, uint32_t ipos)
{
    for (auto& sq : d.inputSequenceBlock) {
        if (&sq == &owner) continue;
        if (sq.input_start_idx != 0xFFFFFFFF && sq.input_start_idx >= ipos)
            sq.input_start_idx++;
    }
}

static uint64_t ParseHexU64(const char* p)
{
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    uint64_t val = 0;
    for (; *p; ++p) {
        val <<= 4;
        if      (*p >= '0' && *p <= '9') val |= (uint64_t)(*p - '0');
        else if (*p >= 'a' && *p <= 'f') val |= (uint64_t)(*p - 'a' + 10);
        else if (*p >= 'A' && *p <= 'F') val |= (uint64_t)(*p - 'A' + 10);
    }
    return val;
}

static uint32_t ParseHexU32(const char* p)
{
    return (uint32_t)ParseHexU64(p);
}

// Build "#N  n, b, n, b" (or "(empty)") from a sequence's inputs. Body capped at 50 chars.
static void FormatInputSequenceListLabel(char* out, int outSz, int idx,
                                         const ParsedInputSequence& seq,
                                         const std::vector<ParsedInput>& inps)
{
    std::string body;
    if (seq.input_start_idx != 0xFFFFFFFF && seq.input_amount > 0) {
        for (uint32_t j = 0; j < seq.input_amount; ++j) {
            const uint32_t k = seq.input_start_idx + j;
            if (k >= (uint32_t)inps.size()) break;
            std::string part = LabelDB::ParseCommand(inps[k].command);
            while (!part.empty() && (part.front() == ' ' || part.front() == '\t'))
                part.erase(part.begin());
            while (!part.empty() && (part.back() == ' ' || part.back() == '\t'))
                part.pop_back();
            if (part.empty()) part = "NONE";
            if (!body.empty()) body += ", ";
            body += part;
        }
    }
    if (body.empty())
        body = "(empty)";
    else if (body.size() > 50) {
        body.resize(47);
        body += "...";
    }
    snprintf(out, outSz, "#%d  %s", idx, body.c_str());
}

void MovesetEditorWindow::RenderSubWin_InputSequences()
{
    if (!m_inputSeqWin.open) return;
    if (m_inputSeqWin.pendingFocus) { m_inputSeqWin.pendingFocus = false; return; }
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("InputSequences", 900.0f, 500.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Input Sequences##blkwin").c_str(), &m_inputSeqWin.open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    auto& seqs = m_data.inputSequenceBlock;
    auto& inps = m_data.inputBlock;

    float& listW = SectionW("iseq_list", 260.0f);
    float& hdrW  = SectionW("iseq_hdr",  220.0f);

    // ---- Pane 1: sequence list ----
    ImGui::BeginChild("##iseq_list", ImVec2(listW, 0.0f), true);
    {
        ImGui::TextDisabled("Input Sequences (%d)", (int)seqs.size());
        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        ImGui::BeginChild("##iseqlist_sl", ImVec2(0, 0), false);
        for (int i = 0; i < (int)seqs.size(); ++i)
        {
            char lbl[80];
            FormatInputSequenceListLabel(lbl, sizeof(lbl), i, seqs[i], inps);
            ImGui::PushID(i);
            bool sel = (m_inputSeqWin.sel.outer == i);
            if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) {
                m_inputSeqWin.sel.outer = i; m_inputSeqWin.sel.inner = 0;
            }
            if (sel && m_inputSeqWin.sel.scrollOuter) {
                ImGui::SetScrollHereY(0.5f);
                m_inputSeqWin.sel.scrollOuter = false;
            }
            RowResult rr = ListRow(false, i > 0, i < (int)seqs.size() - 1, true, true, true, true, sel, /*insertOnly*/true);
            if (rr.act != ListAction::None) { pendAct = rr.act; pendK = i; pendInsAfter = rr.insertAfter; }
            ImGui::PopID();
        }
        ImGui::EndChild();

        if (pendAct != ListAction::None && pendK >= 0) {
            int idx = pendK;
            if (pendAct == ListAction::Insert) {
                DisableLiveEditing();
                uint32_t ipos = pendInsAfter ? (uint32_t)idx + 1 : (uint32_t)idx;
                ParsedInputSequence ns{}; ns.input_start_idx = 0xFFFFFFFF;
                seqs.insert(seqs.begin() + ipos, ns);
                m_inputSeqWin.sel.outer = (int)ipos; m_inputSeqWin.sel.inner = 0; m_dirty = true;
            } else if (pendAct == ListAction::Duplicate) {
                DisableLiveEditing();
                // Deep-copy inputs into fresh slots so the duplicate does not share the original slice.
                ParsedInputSequence ns = seqs[idx];
                if (ns.input_start_idx != 0xFFFFFFFF && ns.input_amount > 0) {
                    const uint32_t srcStart = ns.input_start_idx;
                    const uint32_t newStart = (uint32_t)inps.size();
                    inps.reserve(inps.size() + ns.input_amount);
                    for (uint32_t j = 0; j < ns.input_amount && (srcStart + j) < inps.size(); ++j) {
                        ParsedInput tmp = inps[srcStart + j];
                        inps.push_back(tmp);
                    }
                    ns.input_start_idx = newStart;
                }
                seqs.insert(seqs.begin() + idx + 1, ns);
                m_inputSeqWin.sel.outer = idx + 1; m_inputSeqWin.sel.inner = 0; m_dirty = true;
            } else if (pendAct == ListAction::Remove) {
                DisableLiveEditing();
                seqs.erase(seqs.begin() + idx);
                if (m_inputSeqWin.sel.outer >= (int)seqs.size())
                    m_inputSeqWin.sel.outer = (std::max)(0, (int)seqs.size() - 1);
                m_inputSeqWin.sel.inner = 0; m_dirty = true;
            } else if (pendAct == ListAction::MoveUp || pendAct == ListAction::MoveDown) {
                int ni = idx + (pendAct == ListAction::MoveUp ? -1 : 1);
                if (ni >= 0 && ni < (int)seqs.size()) {
                    std::swap(seqs[idx], seqs[ni]);
                    m_inputSeqWin.sel.outer = ni; m_dirty = true;
                    QueueLiveTouch(LiveTouch::InputSequence, (uint32_t)idx, (uint32_t)ni);
                }
            }
        }
    }
    ImGui::EndChild();

    VSplitter("##iseq_sp1", &listW, 120.0f, 280.0f);

    // ---- Pane 2: sequence header ----
    ImGui::BeginChild("##iseq_hdr", ImVec2(hdrW, 0.0f), true);
    if (m_inputSeqWin.sel.outer >= 0 && m_inputSeqWin.sel.outer < (int)seqs.size())
    {
        ParsedInputSequence& s = seqs[m_inputSeqWin.sel.outer];
        ImGui::TextDisabled("input_sequence #%d", m_inputSeqWin.sel.outer);
        ImGui::Separator();
        if (BeginPropTable("##iseqdt", false, 140.0f))
        {
            if (RowU16Edit("##is_wf", InputSeqLabel::InputWindowFrames, s.input_window_frames,
                           FieldTT::InputSeq::InputWindowFrames)) {
                m_dirty = true;
                QueueLiveTouch(LiveTouch::InputSequence, (uint32_t)m_inputSeqWin.sel.outer);
            }
            // Read-only: length is owned by pane-3 insert/remove/dup.
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextDisabled("%s", InputSeqLabel::InputAmount);
            ShowFieldTooltip(FieldTT::InputSeq::InputAmount);
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%u", s.input_amount);
            ImGui::EndTable();
        }
    }
    else
    {
        ImGui::TextDisabled("No sequence selected");
    }
    ImGui::EndChild();

    VSplitter("##iseq_sp2", &hdrW, 140.0f, 200.0f);

    // ---- Pane 3: inputs for selected sequence ----
    ImGui::BeginChild("##iseq_inputs", ImVec2(0.0f, 0.0f), true);
    if (m_inputSeqWin.sel.outer >= 0 && m_inputSeqWin.sel.outer < (int)seqs.size())
    {
        ParsedInputSequence& s = seqs[m_inputSeqWin.sel.outer];

        ImGui::TextDisabled("inputs  (seq #%d,  amount=%u)", m_inputSeqWin.sel.outer, s.input_amount);
        ImGui::Separator();

        ListAction pendInpAct = ListAction::None; int pendInpK = -1; bool pendInpInsAfter = false;

        static constexpr ImVec4 kBlockBg = {0.14f, 0.14f, 0.18f, 1.00f};
        static constexpr ImVec4 kSelBg   = {0.22f, 0.22f, 0.30f, 1.00f};
        const ImGuiStyle& isty = ImGui::GetStyle();
        // Header + command hex + label + direction + button rows
        float inpCardH = ListRowHeight() + 2.0f + isty.ItemSpacing.y
                       + ImGui::GetFrameHeight() * 3.0f
                       + ImGui::GetTextLineHeight()
                       + isty.ItemSpacing.y * 3.0f
                       + isty.WindowPadding.y * 2.0f;

        ImGui::BeginChild("##inp_scroll", ImVec2(0, 0), false);
        if (s.input_start_idx != 0xFFFFFFFF)
        {
            const uint32_t end = s.input_start_idx + s.input_amount;
            for (uint32_t k = s.input_start_idx; k < end && k < (uint32_t)inps.size(); ++k)
            {
                ParsedInput& inp = inps[k];
                const int localIdx = (int)(k - s.input_start_idx);
                bool sel = (m_inputSeqWin.sel.inner == localIdx);
                ImGui::PushStyleColor(ImGuiCol_ChildBg, sel ? kSelBg : kBlockBg);
                char cardId[24]; snprintf(cardId, sizeof(cardId), "##inp_%u", k);
                if (ImGui::BeginChild(cardId, ImVec2(-1.0f, inpCardH), ImGuiChildFlags_Borders))
                {
                    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseClicked(0))
                        m_inputSeqWin.sel.inner = localIdx;
                    ImGui::TextDisabled("#%d", localIdx);
                    RowResult rr = ListRowCard(localIdx > 0, (uint32_t)(localIdx + 1) < s.input_amount, true, true, true, true, sel);
                    if (rr.act != ListAction::None) { pendInpAct = rr.act; pendInpK = localIdx; pendInpInsAfter = rr.insertAfter; }

                    ImGui::SetNextItemWidth(-1.0f);
                    char cmdId[24]; snprintf(cmdId, sizeof(cmdId), "##inp_cmd%u", k);
                    char hexBuf[20];
                    snprintf(hexBuf, sizeof(hexBuf), "0x%016llX", (unsigned long long)inp.command);
                    ImGui::InputText(cmdId, hexBuf, sizeof(hexBuf), ImGuiInputTextFlags_CharsHexadecimal);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        inp.command = ParseHexU64(hexBuf);
                        m_dirty = true;
                        QueueLiveTouch(LiveTouch::Input, k);
                    }

                    ImGui::Text("Command: %s", LabelDB::ParseCommand(inp.command));

                    ImGui::TextDisabled("direction");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1.0f);
                    char dirId[24]; snprintf(dirId, sizeof(dirId), "##inp_dir%u", k);
                    char dirBuf[12];
                    snprintf(dirBuf, sizeof(dirBuf), "0x%08X", inp.direction);
                    ImGui::InputText(dirId, dirBuf, sizeof(dirBuf), ImGuiInputTextFlags_CharsHexadecimal);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        inp.direction = ParseHexU32(dirBuf);
                        m_dirty = true;
                        QueueLiveTouch(LiveTouch::Input, k);
                    }

                    ImGui::TextDisabled("button");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1.0f);
                    char btnId[24]; snprintf(btnId, sizeof(btnId), "##inp_btn%u", k);
                    char btnBuf[12];
                    snprintf(btnBuf, sizeof(btnBuf), "0x%08X", inp.button);
                    ImGui::InputText(btnId, btnBuf, sizeof(btnBuf), ImGuiInputTextFlags_CharsHexadecimal);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        inp.button = ParseHexU32(btnBuf);
                        m_dirty = true;
                        QueueLiveTouch(LiveTouch::Input, k);
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleColor();
                ImGui::Spacing();
            }
        }
        ImGui::EndChild();

        if (pendInpAct != ListAction::None && pendInpK >= 0)
        {
            bool hasRange = (s.input_start_idx != 0xFFFFFFFF);
            if (pendInpAct == ListAction::Insert) {
                DisableLiveEditing();
                const bool wasEmpty = (s.input_start_idx == 0xFFFFFFFF);
                uint32_t ipos = wasEmpty ? (uint32_t)inps.size()
                    : s.input_start_idx + (uint32_t)(pendInpInsAfter ? pendInpK + 1 : pendInpK);
                inps.insert(inps.begin() + ipos, ParsedInput{});
                ShiftInputStartRefs(m_data, s, ipos);
                if (wasEmpty) s.input_start_idx = ipos;
                s.input_amount++; m_dirty = true;
                m_inputSeqWin.sel.inner = pendInpInsAfter ? pendInpK + 1 : pendInpK;
            } else if (pendInpAct == ListAction::Duplicate && hasRange) {
                DisableLiveEditing();
                uint32_t absSrc = s.input_start_idx + (uint32_t)pendInpK;
                uint32_t ipos   = s.input_start_idx + (uint32_t)pendInpK + 1;
                ParsedInput copy = inps[absSrc];
                inps.insert(inps.begin() + ipos, copy);
                ShiftInputStartRefs(m_data, s, ipos);
                s.input_amount++; m_dirty = true;
                m_inputSeqWin.sel.inner = pendInpK + 1;
            } else if (pendInpAct == ListAction::Remove && hasRange) {
                DisableLiveEditing();
                uint32_t absPos = s.input_start_idx + (uint32_t)pendInpK;
                inps.erase(inps.begin() + absPos);
                for (auto& sq : m_data.inputSequenceBlock) {
                    if (sq.input_start_idx != 0xFFFFFFFF && sq.input_start_idx > absPos)
                        sq.input_start_idx--;
                }
                s.input_amount--;
                if (m_inputSeqWin.sel.inner > 0 && (uint32_t)m_inputSeqWin.sel.inner >= s.input_amount)
                    m_inputSeqWin.sel.inner--;
                m_dirty = true;
            } else if ((pendInpAct == ListAction::MoveUp || pendInpAct == ListAction::MoveDown) && hasRange) {
                int nl = pendInpK + (pendInpAct == ListAction::MoveUp ? -1 : 1);
                if (nl >= 0 && (uint32_t)nl < s.input_amount) {
                    uint32_t a = s.input_start_idx + (uint32_t)pendInpK;
                    uint32_t b = s.input_start_idx + (uint32_t)nl;
                    std::swap(inps[a], inps[b]);
                    m_inputSeqWin.sel.inner = nl; m_dirty = true;
                    QueueLiveTouch(LiveTouch::Input, a, b);
                }
            }
        }
    }
    else
    {
        ImGui::TextDisabled("No sequence selected");
    }
    ImGui::EndChild();

    ImGui::End();
}

// -------------------------------------------------------------
//  Parryable Moves subwindow
//  3-panel: outer groups | inner items | detail
//  Terminator: move_id == 0
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSubWin_ParryableMoves()
{
    if (!m_parryWinOpen) return;
    ImGui::SetNextWindowSize(LayoutStore::Get().GetWin("ParryableMoves", 500.0f, 380.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Parryable Moves##blkwin").c_str(), &m_parryWinOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    auto& block = m_data.parryableMoveBlock;
    auto isPmEnd = +[](const ParsedParryableMove& pm) -> bool { return pm.value == 0; };
    auto mkPmGroups = [&]{ return ComputeGroups(block, isPmEnd); };
    auto groups = mkPmGroups();

    // Resolve ordinal_id hash → move displayName for labeling.
    auto ordinalToName = [&](uint32_t ordinal) -> const char* {
        for (const auto& mv : m_data.moves)
            if (mv.ordinal_id2 == ordinal && !mv.displayName.empty())
                return mv.displayName.c_str();
        return nullptr;
    };

    float& outerW = SectionW("pm_outer", 0.0f);
    float& innerW = SectionW("pm_inner", 0.0f);
    {
        float def = ImGui::GetContentRegionAvail().x / 3.0f - ImGui::GetStyle().ItemSpacing.x;
        if (outerW <= 0.0f) outerW = def;
        if (innerW <= 0.0f) innerW = def;
    }

    // Outer list
    ImGui::BeginChild("##pm_outer", ImVec2(outerW, 0.0f), true);
    {
        ImGui::TextDisabled("lists (%d)", (int)groups.size());        ImGui::Separator();

        ListAction outerAct = ListAction::None;

        ImGui::BeginChild("##pm_outer_sl", ImVec2(0, 0), false);
        for (int gi = 0; gi < (int)groups.size(); ++gi) {
            uint32_t items = groups[gi].second;
            char lbl[48]; snprintf(lbl, sizeof(lbl), "#%u  %u items##pmg%d", groups[gi].first, items, gi);
            ImGui::PushID(gi);
            bool s = (m_parryWinSel.outer == gi);
            if (ImGui::Selectable(lbl, s)) { m_parryWinSel.outer = gi; m_parryWinSel.inner = 0; }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { m_parryWinSel.outer = gi; m_parryWinSel.inner = 0; }
            ListAction a = OuterListContextMenu("ParryableMove-list");
            if (a != ListAction::None) outerAct = a;
            if (s && m_parryWinSel.scrollOuter) { ImGui::SetScrollHereY(0.5f); m_parryWinSel.scrollOuter = false; }
            ImGui::PopID();
        }
        { ListAction a = OuterListBgMenu("##pm_outer_bg", "ParryableMove-list"); if (a != ListAction::None) outerAct = a; }
        ImGui::EndChild();

        bool hasOuter = (m_parryWinSel.outer < (int)groups.size());
        if (outerAct == ListAction::Insert) {
            DisableLiveEditing();
            uint32_t insertPos = hasOuter
                ? groups[m_parryWinSel.outer].first + groups[m_parryWinSel.outer].second
                : (uint32_t)block.size();
            ParsedParryableMove term{}; term.value = 0;
            block.insert(block.begin() + insertPos, term);
            m_parryWinSel.outer = hasOuter ? m_parryWinSel.outer + 1 : 0;
            m_parryWinSel.inner = 0; m_dirty = true;
            groups = mkPmGroups();
        } else if (outerAct == ListAction::Duplicate && hasOuter) {
            DisableLiveEditing();
            uint32_t gf = groups[m_parryWinSel.outer].first, gc = groups[m_parryWinSel.outer].second;
            for (uint32_t k = 0; k < gc; ++k) block.push_back(block[gf + k]);
            m_dirty = true; groups = mkPmGroups();
        } else if (outerAct == ListAction::Remove && hasOuter) {
            DisableLiveEditing();
            uint32_t gf = groups[m_parryWinSel.outer].first, gc = groups[m_parryWinSel.outer].second;
            int co = m_parryWinSel.outer;
            // parryable moves not referenced by other blocks
            for (int i = (int)gc - 1; i >= 0; --i)
                block.erase(block.begin() + gf + (uint32_t)i);
            m_parryWinSel.outer = (std::max)(0, co - 1); m_parryWinSel.inner = 0; m_dirty = true;
            groups = mkPmGroups();
        }
    }
    ImGui::EndChild();

    VSplitter("##pm_sp1", &outerW, 90.0f, 220.0f);
    groups = mkPmGroups();

    // Inner list
    ImGui::BeginChild("##pm_inner", ImVec2(innerW, 0.0f), true);
    {
        bool hasOuter = (m_parryWinSel.outer < (int)groups.size());

        int innerReal = hasOuter ? (int)groups[m_parryWinSel.outer].second - 1 : 0;
        ImGui::TextDisabled("Parryable (%d)", innerReal < 0 ? 0 : innerReal);        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        ImGui::BeginChild("##pm_inner_sl", ImVec2(0, 0), false);
        hasOuter = (m_parryWinSel.outer < (int)groups.size());
        if (hasOuter)
        {
            uint32_t start = groups[m_parryWinSel.outer].first;
            uint32_t count = groups[m_parryWinSel.outer].second;
            for (uint32_t k = 0; k < count; ++k)
            {
                uint32_t idx = start + k;
                if (idx >= (uint32_t)block.size()) break;
                const ParsedParryableMove& pm = block[idx];
                const bool isEnd = isPmEnd(pm);
                char lbl[128];
                if (isEnd) {
                    snprintf(lbl, sizeof(lbl), "#%u  [END]##pmi%u", k, idx);
                } else {
                    const char* mvName = ordinalToName(pm.value);
                    if (mvName) snprintf(lbl, sizeof(lbl), "#%u  %s##pmi%u", k, mvName, idx);
                    else        snprintf(lbl, sizeof(lbl), "#%u  0x%X##pmi%u", k, pm.value, idx);
                }
                ImGui::PushID((int)k);
                if (isEnd) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 0.5f, 0.5f, 1.0f));
                bool sel = (m_parryWinSel.inner == (int)k);
                if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) m_parryWinSel.inner = (int)k;
                if (isEnd) ImGui::PopStyleColor();

                bool canUp   = !isEnd && k > 0;
                bool canDown = !isEnd && (int)k < (int)count - 2;
                bool canInsB = isEnd ? true : (k > 0);
                bool canInsA = !isEnd;
                RowResult rr = ListRow(isEnd, canUp, canDown, !isEnd, !isEnd, canInsB, canInsA, sel);
                if (rr.act != ListAction::None) { pendAct = rr.act; pendK = (int)k; pendInsAfter = rr.insertAfter; }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action ----
        if (pendAct != ListAction::None && hasOuter && pendK >= 0) {
            uint32_t gf = groups[m_parryWinSel.outer].first, gc = groups[m_parryWinSel.outer].second;
            ParsedParryableMove nm{}; nm.value = 1;
            if (ApplyRowAction2Level(this, m_data, m_dirty, m_parryWinSel.inner, block, gf, gc,
                                     pendAct, pendK, pendInsAfter,
                                     &NoRefFixup, &NoRefCount, nm, "ParryableMove",
                                     LiveTouch::Parryable))
                groups = mkPmGroups();
        }
    }
    ImGui::EndChild();

    VSplitter("##pm_sp2", &innerW, 90.0f, 130.0f);

    // Detail
    ImGui::BeginChild("##pm_detail", ImVec2(0.0f, 0.0f), false);
    if (m_parryWinSel.outer < (int)groups.size())
    {
        uint32_t start = groups[m_parryWinSel.outer].first;
        uint32_t idx   = start + (uint32_t)m_parryWinSel.inner;
        if (idx < (uint32_t)block.size())
        {
            ParsedParryableMove& pm = m_data.parryableMoveBlock[idx];
            const bool isEnd = (pm.value == 0);
            {
                const char* mvName = (!isEnd) ? ordinalToName(pm.value) : nullptr;
                if (mvName)
                    ImGui::TextDisabled("parryable_move #%u  (block[%u])  →  %s",
                        m_parryWinSel.inner, idx, mvName);
                else
                    ImGui::TextDisabled("parryable_move #%u  (block[%u])%s",
                        m_parryWinSel.inner, idx, isEnd ? "  [END]" : "");
            }
            ImGui::Separator();
            if (BeginPropTable("##pmdt"))
            {
                if (RowU32Edit("##pm_val", ParryableMoveLabel::Value, pm.value, FieldTT::Parry::Value)) m_dirty = true;
                ImGui::EndTable();
            }
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

// -------------------------------------------------------------
//  Dialogues subwindow  (flat list)
//  tk_dialogue: type / id / _0x4 / requirements / voiceclip_key / facial_anim_idx
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSubWin_Dialogues()
{
    if (!m_dialogueWinOpen) return;
    ImGui::SetNextWindowSize(ImVec2(520.0f, 400.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Dialogues##blkwin").c_str(), &m_dialogueWinOpen,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    auto& block = m_data.dialogueBlock;
    int total = (int)block.size();

    // Left: flat list
    ImGui::BeginChild("##dlg_list", ImVec2(200.0f, 0.0f), true);
    {
        ImGui::TextDisabled("Dialogues (%d)", total);        ImGui::Separator();

        ListAction pendAct = ListAction::None; int pendK = -1; bool pendInsAfter = false;

        ImGui::BeginChild("##dlg_list_sl", ImVec2(0, 0), false);
        for (int i = 0; i < total; ++i) {
            const ParsedDialogue& d = block[i];
            char lbl[128];
            const char* dramaLabel = MovesetDataDict::Get().GetDramaLabel(d.type, d.id);
            if (dramaLabel) snprintf(lbl, sizeof(lbl), "#%d  %s##dlgi%d", i, dramaLabel, i);
            else        snprintf(lbl, sizeof(lbl), "#%d  t:%u id:%u##dlgi%d", i, d.type, d.id, i);
            ImGui::PushID(i);
            bool sel = (m_dialogueSel == i);
            if (ImGui::Selectable(lbl, sel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, ListRowHeight()))) m_dialogueSel = i;
            RowResult rr = ListRow(false, i > 0, i < total - 1, true, true, true, true, sel, /*insertOnly*/true);
            if (rr.act != ListAction::None) { pendAct = rr.act; pendK = i; pendInsAfter = rr.insertAfter; }
            ImGui::PopID();
        }
        ImGui::EndChild();

        // ---- Apply the deferred row action (flat, unreferenced) ----
        if (pendAct != ListAction::None && pendK >= 0) {
            ParsedDialogue nd{}; nd.req_list_idx = 0xFFFFFFFF;
            ApplyRowActionFlat(this, m_data, m_dirty, m_dialogueSel, block, pendAct, pendK, pendInsAfter,
                               nullptr, nullptr, nullptr, nd, "Dialogue", LiveTouch::Dialogue);
            total = (int)block.size();
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();

    // Right: detail
    ImGui::BeginChild("##dlg_detail", ImVec2(0.0f, 0.0f), false);
    if (m_dialogueSel >= 0 && m_dialogueSel < total) {
        ParsedDialogue& d = m_data.dialogueBlock[m_dialogueSel];
        ImGui::TextDisabled("dialogue #%d", m_dialogueSel); ImGui::Separator();
        if (BeginPropTable("##dlgdt")) {
            { uint32_t tmp = d.type;
              if (RowU32Edit("##dlg_type", DialogueLabel::Type, tmp, FieldTT::Dialogue::Type)) { d.type = (uint16_t)tmp; m_dirty = true; } }
            { uint32_t tmp = d.id;
              if (RowU32Edit("##dlg_id", DialogueLabel::Id, tmp, FieldTT::Dialogue::Id)) { d.id = (uint16_t)tmp; m_dirty = true; } }
            if (RowU32Edit("##dlg_0x4", DialogueLabel::F0x4, d._0x4, FieldTT::Dialogue::F0x4)) m_dirty = true;
            {
                bool valid = (d.req_list_idx != 0xFFFFFFFF) &&
                             (d.req_list_idx < (uint32_t)m_data.requirementBlock.size());
                auto r = RowIdxEditLink("##dlg_req", DialogueLabel::Requirements, d.req_list_idx, valid);
                if (r.changed) m_dirty = true;
                if (r.navigate) {
                    const auto& blk = m_data.requirementBlock;
                    auto grps = ComputeGroups(blk, +[](const ParsedRequirement& rr)->bool{ return rr.req==GameStatic::Get().data.reqListEnd; });
                    int gi = FindGroupOuter(grps, d.req_list_idx);
                    if (gi >= 0) { m_reqWinSel.outer = gi; m_reqWinSel.inner = 0; m_reqWinSel.scrollOuter = true; }
                    m_reqWinOpen = true; m_reqWinFocus = true; m_reqWinFocus = true;
                }
            }
            if (RowU32Edit("##dlg_vckey", DialogueLabel::VoiceclipKey, d.voiceclip_key,   FieldTT::Dialogue::VoiceclipKey))  m_dirty = true;
            {
                const char* vcName = LabelDB::Get().GetMoveName(d.voiceclip_key);
                if (vcName) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextDisabled("%s", vcName);
                }
            }
            if (RowU32Edit("##dlg_fanim", DialogueLabel::FacialAnimIdx, d.facial_anim_idx, FieldTT::Dialogue::FacialAnimIdx)) m_dirty = true;
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

// -------------------------------------------------------------
//  Cinematics (camera redirect) sub-window
//  Loads <folder>/polaris/cinematic.json, lists per-character redirectable camera sequences
//  (rage/throw + intro/outro only), and edits the per-id "overrides" map. Save rewrites ONLY the
//  overrides block, preserving the game-resolved catalog.
// -------------------------------------------------------------

// Derive the season bucket ("polaris" / "polaris01"..) from an existing entry's src (by "/game/" or
// "/demo/" marker), else "polaris".
static std::string DeriveFolder(const CineManifest& m, const std::string& marker)
{
    for (const auto& e : m.entries) {
        size_t g = e.src.find(marker);
        if (g != std::string::npos) {
            size_t a = g + marker.size(), b = e.src.find('/', a);
            if (b != std::string::npos) return e.src.substr(a, b - a);
        }
    }
    return "polaris";
}

// Default `src` for an entry the moveset/extraction didn't provide (editor-added slot, rage
// placeholder): the path the game itself would request for this slot. Never empty -- the Loader
// skips entries without a src even when an override is set. Season: sequence DB / live table when
// the slot exists, else the manifest's existing entries.
static std::string DefaultCineSrc(const CineManifest& m, const CineManifestEntry& e)
{
    const char* base = "game"; int side = CINE_SIDE_THROW, idx = e.num; std::string tail;
    if (e.group == "rage")       { side = CINE_SIDE_RAGE; idx = 0; tail = CineRageTail(m.code, e.sub, e.cam.c_str()); }
    else if (e.group == "throw") { tail = CineThrowTail(m.code, e.num, e.cam.c_str()); }
    else {
        base = "demo";
        const bool intro = (e.group == "intro"), lose = (e.group == "lose");
        side = intro ? CINE_SIDE_INTRO : lose ? CINE_SIDE_LOSE : CINE_SIDE_OUTRO;
        tail = CineDemoTail(m.code, intro ? "sta" : lose ? "los" : "win", e.num);
    }
    CineSeqResolve r = ResolveCineSeq(m.seasons, base, side, idx, tail);
    std::string folder = (r.state == CineSeqState::Ok) ? r.folder
                                                       : DeriveFolder(m, std::string("/") + base + "/");
    return std::string("/Game/cinematics/") + base + "/" + folder + "/" + tail;
}

void MovesetEditorWindow::LoadCinematicsManifest()
{
    m_cine = LoadCineManifest(m_data.folderPath);
    m_cineEdit.assign(m_cine.entries.size(), std::string());
    for (size_t i = 0; i < m_cine.entries.size(); ++i) {
        CineManifestEntry& e = m_cine.entries[i];
        if (e.src.empty()) { e.src = DefaultCineSrc(m_cine, e); m_dirty = true; } // repair: Loader needs a src
        e.hasExists = false;   // existence is only checked at extraction; not shown in the editor
        m_cineEdit[i] = e.overridePath.empty() ? e.src : e.overridePath;
    }
    m_cineSel = -1;
    m_cineLoaded = true;
}


// The index the moveset property actually references for this sequence:
//   rage: 0x838E param (pre=5, finish=6, finishko=7)   throw: 0x838E param (NN+8)
//   intro/outro: 0x8314 "no"
static int CinePropIndex(const CineManifestEntry& e)
{
    if (e.group == "rage")  return e.sub == "pre" ? 5 : e.sub == "finish" ? 6 : e.sub == "finishko" ? 7 : -1;
    if (e.group == "throw") return e.num + 8;
    return e.num; // intro / outro
}

// Sequence name (cam-agnostic; P1/P2 are shown as separate Source columns in the row).
static std::string CineRowName(const CineManifestEntry& e)
{
    if (e.group == "rage")  return e.sub == "pre" ? "RageArt(PRE)" : e.sub == "finishko" ? "RageArtFinish" : "RageArt";
    if (e.group == "throw") return "throw " + std::to_string(e.num + 1);
    if (e.group == "intro") return "Intro " + std::to_string(e.num);
    if (e.group == "lose")  return "Lose " + std::to_string(e.num);
    return "Outro " + std::to_string(e.num);
}

// -------------------------------------------------------------
//  UE Data window, character section: <folder>/polaris/effect.json
//    PolarisCharActor  -- character BP class path (shown, not editable: the Loader does not
//                         redirect the character BP yet; the field is kept in the file for later)
//    PolarisCharEffect -- DA_CharacterEffect data asset the Loader loads in place of the slot
//                         character's. Editing stores an "override"; the source stays in data_asset.
//  The effect list is read-only reference data (EffectDB): custom assets come from UE modding.
// -------------------------------------------------------------
// Package presence (UePackageIndex) for the UE Data window.
static std::string UePkgStatusLine(const std::string& path)
{
    UePackageIndex& idx = UePackageIndex::Get();
    switch (idx.GetState()) {
        case UePackageIndex::State::NotBuilt: return "Package check: game folder not set (Settings).";
        case UePackageIndex::State::Building: return "Package check: scanning...";
        case UePackageIndex::State::Failed:   return "Package check: " + idx.StatusText();
        default: break;
    }
    UePkgHit h = idx.Find(path);
    if (!h.found)        return "Not found in the game or in installed mods.";
    if (h.alsoInGame)    return "In mod: " + h.container + "  (overrides the game's)";
    if (h.mod)           return "In mod: " + h.container;
    return "In game: " + h.container;
}

// Status mark: green check = game, orange check = mod, red X = missing
// ("..." while scanning, "?" when the scan is unavailable). Ordered so max() = worst.
enum class UePkgMark { Game = 0, Mod = 1, Missing = 2, Pending = 3, Unknown = 4 };

static UePkgMark UePkgMarkFor(const std::string& path)
{
    UePackageIndex& idx = UePackageIndex::Get();
    switch (idx.GetState()) {
        case UePackageIndex::State::Building: return UePkgMark::Pending;
        case UePackageIndex::State::Ready:    break;
        default:                              return UePkgMark::Unknown;
    }
    UePkgHit h = idx.Find(path);
    return !h.found ? UePkgMark::Missing : h.mod ? UePkgMark::Mod : UePkgMark::Game;
}

// Draws the mark in a frame-height square (an item: IsItemHovered works right after).
static void UePkgDrawMark(UePkgMark m)
{
    const float  h  = ImGui::GetFrameHeight();
    const ImVec2 p  = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(h, h));
    ImDrawList* dl  = ImGui::GetWindowDrawList();
    const float pad = h * 0.24f, sz = h - pad * 2.0f;
    const ImVec2 a(p.x + pad, p.y + pad), b(p.x + h - pad, p.y + h - pad);
    switch (m) {
        case UePkgMark::Game:    ImGui::RenderCheckMark(dl, a, IM_COL32(90, 220, 110, 255), sz); break;
        case UePkgMark::Mod:     ImGui::RenderCheckMark(dl, a, IM_COL32(255, 160, 40, 255), sz); break;
        case UePkgMark::Missing: {
            const ImU32 c = IM_COL32(240, 80, 70, 255);
            const float t = (sz / 5.0f > 1.5f) ? sz / 5.0f : 1.5f;
            dl->AddLine(a, b, c, t);
            dl->AddLine(ImVec2(a.x, b.y), ImVec2(b.x, a.y), c, t);
            break;
        }
        default: {
            const char*  s  = (m == UePkgMark::Pending) ? "..." : "?";
            const ImVec2 ts = ImGui::CalcTextSize(s);
            dl->AddText(ImVec2(p.x + (h - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f),
                        ImGui::GetColorU32(ImGuiCol_TextDisabled), s);
            break;
        }
    }
}

static void UePkgStatusTag(const std::string& path)
{
    UePkgDrawMark(UePkgMarkFor(path));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", UePkgStatusLine(path).c_str());
}

void MovesetEditorWindow::RenderUeDataCharacterSection()
{
    // Package presence index: built once on first use; Rescan after installing / removing mods.
    {
        UePackageIndex& idx = UePackageIndex::Get();
        const std::string& root = Config::Get().data.gameRootDir;
        const std::string paks = root.empty() ? std::string() : root + "\\Polaris\\Content\\Paks";
        if (idx.GetState() == UePackageIndex::State::NotBuilt && !paks.empty()) idx.BuildAsync(paks);
        ImGui::BeginDisabled(paks.empty() || idx.GetState() == UePackageIndex::State::Building);
        if (ImGui::SmallButton("Rescan")) idx.BuildAsync(paks);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Re-read the game's and installed mods' package lists (Paks, incl. Mods / LogicMods).");
        ImGui::SameLine();
        if (paks.empty()) ImGui::TextDisabled("Package check: set the game folder in Settings.");
        else              ImGui::TextDisabled("%s", idx.StatusText().c_str());
        ImGui::Spacing();
    }

    if (!m_fxLoaded) {
        m_fx        = LoadEffectManifest(m_data.folderPath);
        m_snd       = LoadSoundManifest(m_data.folderPath);
        m_fxEdit    = m_fx.EffectivePath();
        m_actorEdit = m_fx.EffectiveActor();
        m_sndEdit   = m_snd.EffectivePath();
        m_fxLoaded  = true;
    }

    // Movesets extracted by an older editor have no effect.json and/or sound.json.
    if (!m_fx.loaded || !m_snd.loaded) {
        const char* missing = (!m_fx.loaded && !m_snd.loaded) ? "polaris/effect.json and sound.json"
                            : !m_fx.loaded ? "polaris/effect.json" : "polaris/sound.json";
        ImGui::TextWrapped("No %s for this moveset (extracted by an older editor version).", missing);
        ImGui::BeginDisabled(m_data.charaCode.empty());
        if (ImGui::Button("Create from defaults")) {
            if (!m_fx.loaded) {
                m_fx = MakeDefaultEffectManifest(m_data.charaCode);
                if (m_fx.loaded) SaveEffectManifest(m_data.folderPath, m_fx);
            }
            if (!m_snd.loaded) {
                m_snd = MakeDefaultSoundManifest(m_data.charaCode);
                if (m_snd.loaded) SaveSoundManifest(m_data.folderPath, m_snd);
            }
            m_fxEdit    = m_fx.EffectivePath();
            m_actorEdit = m_fx.EffectiveActor();
            m_sndEdit   = m_snd.EffectivePath();
        }
        ImGui::EndDisabled();
        if (m_data.charaCode.empty()) { ImGui::SameLine(); ImGui::TextDisabled("(moveset.ini has no OriginalCharacter)"); }
        ImGui::Spacing();
    }

    const ImGuiStyle& st = ImGui::GetStyle();
    const float labelW = ImGui::CalcTextSize("PolarisCharActor").x + st.ItemSpacing.x * 2.0f;
    const float tagW   = ImGui::GetFrameHeight();

    // One editable path cell: the text is override || source (override in yellow), Reset clears
    // the override, an edit equal to the source clears it too. Paths are stored as package paths.
    auto pathCell = [&](const char* id, std::string& edit, std::string& overridePath, const std::string& source,
                        const char* tip, bool enabled) {
        const bool  ov     = !overridePath.empty();
        const float resetW = (ov && enabled) ? ImGui::CalcTextSize("Reset").x + st.FramePadding.x * 2.0f + st.ItemSpacing.x : 0.0f;
        char buf[512]; snprintf(buf, sizeof(buf), "%s", edit.c_str());
        ImGui::PushID(id);
        ImGui::BeginDisabled(!enabled);
        if (ov) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.4f, 1.0f));
        ImGui::SetNextItemWidth(-1.0f - resetW);
        if (ImGui::InputText("##path", buf, sizeof(buf))) edit = buf;
        const bool done = ImGui::IsItemDeactivatedAfterEdit();
        if (ov) ImGui::PopStyleColor();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !ImGui::IsItemActive())
            ImGui::SetTooltip("%s\nPackage path (/Game/.../Name). Empty = source asset.\nsource: %s", tip, source.c_str());
        if (done) {
            const std::string v = UePackagePath(edit);   // "/Game/a/B.B" -> "/Game/a/B"
            if (v.empty() || v == source) overridePath.clear();
            else overridePath = v;
            edit    = overridePath.empty() ? source : overridePath;
            m_dirty = true;   // persisted with the moveset on Save
        }
        if (ov && enabled) {
            ImGui::SameLine();
            if (ImGui::Button("Reset")) { overridePath.clear(); edit = source; m_dirty = true; }
        }
        ImGui::PopID();
    };

    auto labelCell = [&](const char* label, bool enabled) {
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        if (enabled) ImGui::TextUnformatted(label); else ImGui::TextDisabled("%s", label);
    };

    // The Loader requests "<package>.<name><suffix>"; longer paths are ignored.
    auto loaderPathOk = [](const std::string& pkg, size_t suffixLen, size_t maxLen) {
        const size_t slash = pkg.find_last_of('/');
        const size_t name  = (slash == std::string::npos) ? pkg.size() : pkg.size() - slash - 1;
        return pkg.compare(0, 6, "/Game/") == 0 && pkg.size() + 1 + name + suffixLen <= maxLen;
    };
    std::string badRows;

    if (ImGui::BeginTable("##uechar", 3, ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("lbl", ImGuiTableColumnFlags_WidthFixed, labelW);
        ImGui::TableSetupColumn("val", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("pkg", ImGuiTableColumnFlags_WidthFixed, tagW);

        if (m_fx.loaded) {
            // PolarisCharActor
            ImGui::TableNextRow();
            labelCell("PolarisCharActor", true);
            ImGui::TableSetColumnIndex(1);
            pathCell("actor", m_actorEdit, m_fx.charActorOverride, m_fx.charActor,
                     "Character blueprint the Loader spawns in place of the slot character's\n"
                     "(blueprint-driven effects such as move trails come with it).", true);
            ImGui::TableSetColumnIndex(2);
            UePkgStatusTag(m_fx.EffectiveActor());
            if (!loaderPathOk(m_fx.EffectiveActor(), 2, 255)) badRows += " PolarisCharActor";

            // PolarisCharEffect
            ImGui::TableNextRow();
            labelCell("PolarisCharEffect", true);
            ImGui::TableSetColumnIndex(1);
            pathCell("fx", m_fxEdit, m_fx.overridePath, m_fx.dataAsset,
                     "Effect data asset the Loader loads in place of the slot character's.", true);
            ImGui::TableSetColumnIndex(2);
            UePkgStatusTag(m_fx.EffectivePath());
            if (!loaderPathOk(m_fx.EffectivePath(), 0, 254)) badRows += " PolarisCharEffect";
        }

        if (m_snd.loaded) {
            // PolarisCharSound
            ImGui::TableNextRow();
            labelCell("PolarisCharSound", true);
            ImGui::TableSetColumnIndex(1);
            pathCell("snd", m_sndEdit, m_snd.overridePath, m_snd.dataAsset,
                     "Sound bank data asset (SDA_BankChara) the Loader loads in place of the slot character's.", true);
            ImGui::TableSetColumnIndex(2);
            UePkgStatusTag(m_snd.EffectivePath());
            if (!loaderPathOk(m_snd.EffectivePath(), 0, 255)) badRows += " PolarisCharSound";
        }
        ImGui::EndTable();
    }

    if (!badRows.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.40f, 1.0f),
                           "The Loader ignores:%s (path must start with /Game/ and be at most ~250 characters).",
                           badRows.c_str());

    if (!m_fx.loaded) return;
    const std::string& eff = m_fx.EffectivePath();

    // Effect list of the data asset (read-only reference).
    const EffectAssetInfo* info = EffectDB::Get().FindByPath(eff);
    char hdr[96];
    if (info) snprintf(hdr, sizeof(hdr), "Effects (%d)###uefxlist", (int)info->effects.size());
    else      snprintf(hdr, sizeof(hdr), "Effects###uefxlist");
    if (ImGui::CollapsingHeader(hdr)) {
        if (!EffectDB::Get().IsLoaded()) {
            ImGui::TextDisabled("Effect reference DB not loaded (res/effects/data.json).");
        } else if (!info) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("Custom data asset: not in the reference DB. Its effect list is whatever "
                               "the data asset in your UE mod contains.");
            ImGui::TextWrapped("%s", UePkgStatusLine(eff).c_str());
            ImGui::PopStyleColor();
        } else {
            std::string code = info->code;
            for (char& c : code) c = (char)std::toupper((unsigned char)c);
            ImGui::TextDisabled("Read-only reference: %s data asset (vanilla).", code.c_str());
            const int   n    = (int)info->effects.size();
            const float rows = (float)(n < 12 ? n : 12) + 1.5f;
            const ImGuiTableFlags tf = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                       ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;
            if (ImGui::BeginTable("##uefx", 4, tf, ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * rows))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("ID",    ImGuiTableColumnFlags_WidthFixed,  40.0f);
                ImGui::TableSetupColumn("Kind",  ImGuiTableColumnFlags_WidthFixed,  70.0f);
                ImGui::TableSetupColumn("Asset", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Flags", ImGuiTableColumnFlags_WidthFixed, 150.0f);
                ImGui::TableHeadersRow();
                for (const EffectEntry& e : info->effects) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::Text("%d", e.id);
                    ImGui::TableSetColumnIndex(1);
                    if (e.kind == "none") ImGui::TextDisabled("-");
                    else                  ImGui::TextUnformatted(e.kind.c_str());
                    ImGui::TableSetColumnIndex(2);
                    if (e.name.empty()) ImGui::TextDisabled("(empty)");
                    else {
                        ImGui::TextUnformatted(e.name.c_str());
                        if (ImGui::IsItemHovered() && !e.asset.empty()) ImGui::SetTooltip("%s", e.asset.c_str());
                    }
                    ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(e.flags.c_str());
                }
                ImGui::EndTable();
            }
        }
    }
}

void MovesetEditorWindow::RenderSubWin_Cinematics()
{
    // Keep m_cine in memory across window close (edits persist until the moveset is saved).
    if (!m_cineWinOpen) { m_cineHlGroup.clear(); m_cineScrollPending = false; return; }
    if (m_cineWinFocus) { m_cineWinFocus = false; return; } // skip one frame -> reappears focused

    ImGui::SetNextWindowSize(ImVec2(780.0f, 640.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("UE Data##blkwin").c_str(), &m_cineWinOpen,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    {
        ImGui::End();
        return;
    }

    RenderUeDataCharacterSection();

    ImGui::Spacing();
    ImGui::SeparatorText("Cinematics");

    if (!m_cineLoaded) LoadCinematicsManifest();

    if (!m_cine.loaded) {
        ImGui::TextWrapped("No polaris/cinematic.json for this moveset. Re-extract this character "
                           "(with the game running) to generate it.");
        ImGui::End();
        return;
    }

    std::string pendingAddGroup, pendingRemoveGroup;
    int         pendingAddNum = -1, pendingRemoveNum = -1;

    auto commit = [&](size_t i) {
        CineManifestEntry& e = m_cine.entries[i];
        std::string v = m_cineEdit[i];
        if (v.empty() || v == e.src) { e.overridePath.clear(); m_cineEdit[i] = e.src; }
        else e.overridePath = v;
        m_dirty = true;   // persisted with the moveset on Save
    };

    auto sectionBody = [&](const char* group) {
        ImGui::BeginChild("##cbody", ImVec2(0.0f, 0.0f), false);
        {
            const bool dual = (std::string(group) == "rage" || std::string(group) == "throw");
            const int  ncol = dual ? 5 : 4;
            if (ImGui::BeginTable("##t", ncol, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
                ImGui::TableSetupColumn("Index", ImGuiTableColumnFlags_WidthFixed,  44.0f);
                ImGui::TableSetupColumn("Name",  ImGuiTableColumnFlags_WidthFixed, 150.0f);
                if (dual) {
                    ImGui::TableSetupColumn("Source P1", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("Source P2", ImGuiTableColumnFlags_WidthStretch);
                } else {
                    ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthStretch);
                }
                // package mark + room for the "x" remove button of editor-added slots
                const float lastW = ImGui::GetFrameHeight() + 2.0f + ImGui::CalcTextSize("x").x +
                                    ImGui::GetStyle().FramePadding.x * 2.0f;
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, lastW);
                ImGui::TableHeadersRow();

                const std::string g(group);

                // Source cell: edits an existing entry, or a placeholder (a fixed rage sub the moveset
                // doesn't reference) that materialises into an entry when a value is entered + saved.
                auto srcCellFor = [&](int ei, const std::string& sub, int num, const char* cam) {
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::PushID(cam[0] ? cam : "s");
                    if (ei >= 0) {
                        CineManifestEntry& e = m_cine.entries[ei];
                        char buf[512]; snprintf(buf, sizeof(buf), "%s", m_cineEdit[ei].c_str());
                        bool ov = !e.overridePath.empty();
                        if (ov) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.4f, 1.0f));
                        if (ImGui::InputText("##src", buf, sizeof(buf))) m_cineEdit[ei] = buf;
                        bool done = ImGui::IsItemDeactivatedAfterEdit();
                        if (ImGui::IsItemHovered() && !ImGui::IsItemActive()) ImGui::SetTooltip("src: %s", e.src.c_str());
                        if (ov) ImGui::PopStyleColor();
                        if (done) commit((size_t)ei);
                    } else {
                        char buf[512] = { 0 };  // empty placeholder
                        ImGui::InputText("##srcph", buf, sizeof(buf));
                        if (ImGui::IsItemDeactivatedAfterEdit() && buf[0]) {
                            CineManifestEntry e;
                            e.group = g; e.sub = sub; e.num = num; e.cam = (cam[0] ? cam : "");
                            e.overridePath = buf;   // no source camera -> stored as an override target
                            e.src = DefaultCineSrc(m_cine, e); // slot's own request path (Loader needs a src)
                            if (g == "rage")        e.id = "rage_" + sub + "_" + cam;
                            else if (g == "throw") { char nb[8]; snprintf(nb, sizeof(nb), "%02d", num); e.id = std::string("throw_") + nb + "_" + cam; }
                            else                    e.id = g + "_" + std::to_string(num);
                            m_cine.entries.push_back(e);
                            m_cineEdit.push_back(buf);
                            m_dirty = true;
                        }
                    }
                    ImGui::PopID();
                };

                auto rowName = [](const std::string& gg, const std::string& sub, int num) -> std::string {
                    if (gg == "rage")  return sub == "pre" ? "RageArt(PRE)" : sub == "finishko" ? "RageArtFinish" : "RageArt";
                    if (gg == "throw") return "throw " + std::to_string(num + 1);
                    if (gg == "intro") return "Intro " + std::to_string(num);
                    if (gg == "lose")  return "Lose " + std::to_string(num);
                    return "Outro " + std::to_string(num);
                };

                // Build display rows. Rage always shows the 3 fixed subs (the game always tries to load
                // them); a missing one is an empty placeholder. Other sections list existing entries.
                struct RowInfo { int index = 0; std::string sub; int num = -1; int p1 = -1, p2 = -1; };
                std::vector<RowInfo> rowInfos;
                if (g == "rage") {
                    const char* subs[3] = { "pre", "finish", "finishko" };
                    const int   idxs[3] = { 5, 6, 7 };
                    for (int s = 0; s < 3; ++s) {
                        RowInfo ri; ri.index = idxs[s]; ri.sub = subs[s];
                        for (size_t k = 0; k < m_cine.entries.size(); ++k) {
                            const CineManifestEntry& e = m_cine.entries[k];
                            if (e.group == "rage" && e.sub == subs[s]) { if (e.cam == "cam2p") ri.p2 = (int)k; else ri.p1 = (int)k; }
                        }
                        rowInfos.push_back(ri);
                    }
                } else {
                    auto findRI = [&](int index) -> RowInfo* {
                        for (auto& r : rowInfos) if (r.index == index) return &r;
                        rowInfos.push_back(RowInfo{ index, "", -1, -1, -1 }); return &rowInfos.back();
                    };
                    for (size_t k = 0; k < m_cine.entries.size(); ++k) {
                        const CineManifestEntry& e = m_cine.entries[k];
                        if (e.group != g) continue;
                        RowInfo* r = findRI(CinePropIndex(e));
                        r->num = e.num; r->sub = e.sub;
                        if (e.cam == "cam2p") r->p2 = (int)k; else r->p1 = (int)k;
                    }
                    std::sort(rowInfos.begin(), rowInfos.end(), [](const RowInfo& a, const RowInfo& b) { return a.index < b.index; });
                }

                for (const RowInfo& r : rowInfos) {
                    int rep = (r.p1 >= 0) ? r.p1 : r.p2;   // -1 for a rage placeholder row

                    const bool navMatch = !m_cineHlGroup.empty() && g == m_cineHlGroup &&
                                          (g == "rage" ? r.sub == m_cineHlSub : r.num == m_cineHlNum);
                    if (navMatch && rep >= 0) m_cineSel = rep;

                    ImGui::TableNextRow();
                    ImGui::PushID(r.index);

                    // col 0: index — full-row selectable (explicit height so the highlight fills the row)
                    ImGui::TableSetColumnIndex(0);
                    char idxs2[16]; snprintf(idxs2, sizeof(idxs2), "%d", r.index);
                    const bool selected = (rep >= 0 && m_cineSel == rep);
                    if (ImGui::Selectable(idxs2, selected,
                                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                          ImVec2(0.0f, ImGui::GetFrameHeight())))
                        { if (rep >= 0) m_cineSel = rep; }
                    if (navMatch && rep >= 0 && m_cineScrollPending) ImGui::SetScrollHereY(0.4f);

                    // col 1: name (cam-agnostic)
                    ImGui::TableSetColumnIndex(1);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(rowName(g, r.sub, r.num).c_str());

                    // col 2 (+3 if dual): Source(s)
                    ImGui::TableSetColumnIndex(2); srcCellFor(r.p1, r.sub, r.num, dual ? "cam1p" : "");
                    int actCol = 3;
                    if (dual) { ImGui::TableSetColumnIndex(3); srcCellFor(r.p2, r.sub, r.num, "cam2p"); actCol = 4; }

                    // last col: package presence of the row's sequence(s) (worst of P1/P2), then the
                    // remove button for editor-added slots
                    ImGui::TableSetColumnIndex(actCol);
                    if (rep >= 0) {
                        UePkgMark mark = UePkgMark::Game;
                        std::string tip;
                        for (int k : { r.p1, r.p2 }) {
                            if (k < 0) continue;
                            const CineManifestEntry& ce = m_cine.entries[k];
                            const std::string& path = ce.overridePath.empty() ? ce.src : ce.overridePath;
                            const UePkgMark m = UePkgMarkFor(path);
                            if ((int)m > (int)mark) mark = m;
                            if (!tip.empty()) tip += "\n";
                            if (dual) tip += (k == r.p2 ? "P2: " : "P1: ");
                            tip += UePkgStatusLine(path);
                        }
                        UePkgDrawMark(mark);
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip.c_str());
                        CineManifestEntry& e = m_cine.entries[rep];
                        if (e.added) {
                            ImGui::SameLine(0.0f, 2.0f);
                            if (ImGui::SmallButton("x")) { pendingRemoveGroup = e.group; pendingRemoveNum = e.num; }
                        }
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }

            std::string g(group);
            if (g == "throw") {
                int maxNN = -1;
                for (const auto& e : m_cine.entries) if (e.group == "throw" && e.num > maxNN) maxNN = e.num;
                int next = maxNN + 1;
                ImGui::Spacing();
                if (ImGui::Button("Add slot")) { pendingAddGroup = "throw"; pendingAddNum = next; }
                ImGui::SameLine(); ImGui::TextDisabled("(adds throw %d)", next + 1);
            } else if (g == "intro" || g == "outro" || g == "lose") {
                bool present[6] = { false }; int cnt = 0;
                for (const auto& e : m_cine.entries)
                    if (e.group == g) { ++cnt; if (e.num >= 0 && e.num < 6) present[e.num] = true; }
                int next = -1; for (int k = 0; k < 6; ++k) if (!present[k]) { next = k; break; }
                ImGui::Spacing();
                ImGui::BeginDisabled(next < 0);
                if (ImGui::Button("Add slot")) { pendingAddGroup = g; pendingAddNum = next; }
                ImGui::EndDisabled();
                ImGui::SameLine(); ImGui::TextDisabled("(game loads up to 6 -- %d/6)", cnt);
            }
        }
        ImGui::EndChild();
    };

    // Rage | Intro | Outro | Lose | Throw tabs. A Go from a property force-selects the matching tab.
    // (Lose: game 3.03+ "los" cameras.)
    if (ImGui::BeginTabBar("##cine_tabs")) {
        struct CTab { const char* title; const char* group; };
        static const CTab tabs[] = { {"Rage","rage"}, {"Intro","intro"}, {"Outro","outro"}, {"Lose","lose"}, {"Throw","throw"} };
        for (const CTab& t : tabs) {
            int flags = (m_cineScrollPending && m_cineHlGroup == t.group) ? ImGuiTabItemFlags_SetSelected : 0;
            if (ImGui::BeginTabItem(t.title, nullptr, flags)) {
                ImGui::PushID(t.group);
                sectionBody(t.group);
                ImGui::PopID();
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }

    // nav is one-shot: it selected + scrolled this frame; selection persists as the highlight
    m_cineScrollPending = false;
    m_cineHlGroup.clear();

    // -- deferred add/remove (mutates entries; done outside the render loops) --
    if (pendingAddNum >= 0 && !pendingAddGroup.empty()) {
        const std::string& g = pendingAddGroup; int nn = pendingAddNum;
        bool dup = false;
        for (const auto& e : m_cine.entries) if (e.group == g && e.num == nn) { dup = true; break; }
        if (!dup) {
            char nnb[8]; snprintf(nnb, sizeof(nnb), "%02d", nn);
            if (g == "throw") {
                for (const char* cam : { "cam1p", "cam2p" }) {
                    CineManifestEntry e;
                    e.group = "throw"; e.cam = cam; e.num = nn; e.added = true;
                    e.id = std::string("throw_") + nnb + "_" + cam;
                    e.src = DefaultCineSrc(m_cine, e);
                    m_cine.entries.push_back(e);
                    m_cineEdit.push_back(e.src);
                }
            } else { // intro / outro / lose (demo builder)
                CineManifestEntry e;
                e.group = g; e.num = nn; e.added = true;
                e.id = g + "_" + std::to_string(nn);
                e.src = DefaultCineSrc(m_cine, e);
                m_cine.entries.push_back(e);
                m_cineEdit.push_back(e.src);
            }
            m_dirty = true;
            m_cineSel = -1;
        }
    }
    if (pendingRemoveNum >= 0 && !pendingRemoveGroup.empty()) {
        for (size_t i = m_cine.entries.size(); i-- > 0; ) {
            const CineManifestEntry& e = m_cine.entries[i];
            if (e.group == pendingRemoveGroup && e.added && e.num == pendingRemoveNum) {
                m_cine.entries.erase(m_cine.entries.begin() + i);
                if (i < m_cineEdit.size()) m_cineEdit.erase(m_cineEdit.begin() + i);
            }
        }
        m_dirty = true;
        m_cineSel = -1;
    }

    ImGui::End();
}

// -------------------------------------------------------------
//  Reference Finder
// -------------------------------------------------------------

void MovesetEditorWindow::RenderSubWin_ReferenceFinder()
{
    if (!m_refFinder.open) return;

    ImGui::SetNextWindowSize(ImVec2(480.0f, 380.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(WinId("Reference Finder##blkwin").c_str(), &m_refFinder.open,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking))
    { ImGui::End(); return; }

    const int rfPendingTab = m_refFinder.pendingTab;
    m_refFinder.pendingTab = -1;
    if (ImGui::BeginTabBar("##rftabs"))
    {
        if (ImGui::BeginTabItem("Move", nullptr, rfPendingTab == 0 ? ImGuiTabItemFlags_SetSelected : 0))
        {
            ImGui::SetNextItemWidth(200.0f);
            bool doFind = ImGui::InputText("##rfmoveinput", m_refFinder.inputBuf,
                                           sizeof(m_refFinder.inputBuf),
                                           ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            doFind |= ImGui::Button("Find##rffind");

            if (doFind)
            {
                m_refFinder.results.clear();
                m_refFinder.searched   = true;
                m_refFinder.targetMove = -1;

                const char* inp = m_refFinder.inputBuf;
                char* end = nullptr;
                long v = strtol(inp, &end, 10);
                if (end != inp && v >= 0 && (size_t)v < m_data.moves.size())
                {
                    m_refFinder.targetMove = (int)v;
                }
                else
                {
                    std::string query(inp);
                    for (char& ch : query) ch = (char)tolower((unsigned char)ch);
                    for (int i = 0; i < (int)m_data.moves.size(); ++i) {
                        std::string dn = m_data.moves[i].displayName;
                        for (char& ch : dn) ch = (char)tolower((unsigned char)ch);
                        if (dn == query) { m_refFinder.targetMove = i; break; }
                    }
                }

                if (m_refFinder.targetMove >= 0)
                {
                    const uint16_t tgt           = (uint16_t)m_refFinder.targetMove;
                    const uint64_t cancelEnd      = 0x8000;
                    const uint64_t groupCancelEnd = GameStatic::Get().data.groupCancelEnd;

                    auto resolveMove = [&](uint16_t mid) -> int {
                        if (mid < 0x8000) return (int)mid;
                        uint32_t aliasIdx = mid - 0x8000u;
                        if (aliasIdx < m_data.originalAliases.size())
                            return (int)m_data.originalAliases[aliasIdx];
                        return -1;
                    };

                    {
                        uint32_t g = 0, gStart = 0;
                        for (uint32_t i = 0; i < (uint32_t)m_data.cancelBlock.size(); ++i) {
                            const auto& c = m_data.cancelBlock[i];
                            if (c.command == cancelEnd) { ++g; gStart = i + 1; continue; }
                            if (resolveMove(c.move_id) == (int)tgt)
                                m_refFinder.results.push_back({RefFinderState::Hit::Type::Cancel, i, g, gStart});
                        }
                    }

                    {
                        uint32_t g = 0, gStart = 0;
                        for (uint32_t i = 0; i < (uint32_t)m_data.groupCancelBlock.size(); ++i) {
                            const auto& c = m_data.groupCancelBlock[i];
                            if (c.command == groupCancelEnd) { ++g; gStart = i + 1; continue; }
                            if (resolveMove(c.move_id) == (int)tgt)
                                m_refFinder.results.push_back({RefFinderState::Hit::Type::GroupCancel, i, g, gStart});
                        }
                    }

                    // reactionListBlock — check all 14 move fields per entry
                    {
                        for (uint32_t i = 0; i < (uint32_t)m_data.reactionListBlock.size(); ++i) {
                            const auto& rl = m_data.reactionListBlock[i];
                            const uint16_t fields[] = {
                                rl.standing, rl.crouch, rl.ch, rl.crouch_ch,
                                rl.left_side, rl.left_side_crouch, rl.right_side, rl.right_side_crouch,
                                rl.back, rl.back_crouch, rl.block, rl.crouch_block,
                                rl.wallslump, rl.downed
                            };
                            for (uint16_t mid : fields) {
                                if (resolveMove(mid) == (int)tgt) {
                                    m_refFinder.results.push_back({RefFinderState::Hit::Type::ReactionList, i, i, i});
                                    break;
                                }
                            }
                        }
                    }

                    // Post-process: compute owningMoves for each Cancel/GroupCancel hit.
                    std::vector<uint32_t> cGStart(m_data.cancelBlock.size(), 0);
                    {
                        uint32_t gs = 0;
                        for (uint32_t i = 0; i < (uint32_t)m_data.cancelBlock.size(); ++i) {
                            cGStart[i] = gs;
                            if (m_data.cancelBlock[i].command == cancelEnd) gs = i + 1;
                        }
                    }
                    std::unordered_map<uint32_t, std::vector<int>> movesByCGStart;
                    for (int mi = 0; mi < (int)m_data.moves.size(); ++mi) {
                        const auto& mv = m_data.moves[mi];
                        if (mv.cancel_idx  != 0xFFFFFFFF) movesByCGStart[mv.cancel_idx ].push_back(mi);
                        if (mv.cancel2_idx != 0xFFFFFFFF) movesByCGStart[mv.cancel2_idx].push_back(mi);
                    }
                    for (auto& hit : m_refFinder.results) {
                        using HT2 = RefFinderState::Hit::Type;
                        if (hit.type == HT2::Cancel) {
                            auto it = movesByCGStart.find(hit.groupFirst);
                            if (it != movesByCGStart.end()) hit.owningMoves = it->second;
                        } else if (hit.type == HT2::GroupCancel) {
                            for (uint32_t ci = 0; ci < (uint32_t)m_data.cancelBlock.size(); ++ci) {
                                if (m_data.cancelBlock[ci].group_cancel_list_idx != hit.groupFirst) continue;
                                uint32_t cgStart = cGStart[ci];
                                auto it = movesByCGStart.find(cgStart);
                                if (it == movesByCGStart.end()) continue;
                                for (int mi : it->second) {
                                    bool dup = false;
                                    for (int x : hit.owningMoves) { if (x == mi) { dup = true; break; } }
                                    if (!dup) hit.owningMoves.push_back(mi);
                                }
                            }
                        }
                    }
                }
            }

            ImGui::Separator();

            if (!m_refFinder.searched)
            {
                ImGui::TextDisabled("Enter a move index or name and press Find.");
            }
            else if (m_refFinder.targetMove < 0)
            {
                ImGui::TextDisabled("Invalid input.");
            }
            else if (m_refFinder.results.empty())
            {
                ImGui::TextDisabled("No references found for move #%d.", m_refFinder.targetMove);
            }
            else
            {
                ImGui::BeginChild("##rfresults", ImVec2(0.0f, 0.0f), false);

                using HT = RefFinderState::Hit::Type;
                HT lastType = (HT)0xFF;

                for (int ri = 0; ri < (int)m_refFinder.results.size(); ++ri)
                {
                    const auto& h = m_refFinder.results[ri];

                    if (h.type != lastType)
                    {
                        if (lastType != (HT)0xFF) ImGui::Spacing();
                        switch (h.type) {
                        case HT::Cancel:       ImGui::TextDisabled("--- Cancels ---");        break;
                        case HT::GroupCancel:  ImGui::TextDisabled("--- Group Cancels ---");  break;
                        case HT::ReactionList: ImGui::TextDisabled("--- Reaction Lists ---"); break;
                        }
                        lastType = h.type;
                    }

                    char goId[24]; snprintf(goId, sizeof(goId), "Go >##rfgo%d", ri);

                    if (h.type == HT::ReactionList)
                    {
                        ImGui::Text("  Reaction List ID : %u", h.blockIdx);
                        ImGui::SameLine();
                        if (ImGui::SmallButton(goId)) {
                            m_reacWin.selectedIdx   = (int)h.blockIdx;
                            m_reacWin.scrollPending = true;
                            m_reacWin.open          = true;
                    m_reacWin.pendingFocus  = true;
                        }
                    }
                    else
                    {
                        const uint32_t A = h.groupFirst;
                        const uint32_t B = h.blockIdx - h.groupFirst;
                        const uint32_t C = h.blockIdx;

                        const char* typeName = (h.type == HT::Cancel) ? "Cancel" : "Group Cancel";
                        ImGui::Text("  %s List ID : %u | Item Idx : %u | Absolute ID : %u",
                                    typeName, A, B, C);
                        ImGui::SameLine();
                        if (ImGui::SmallButton(goId))
                        {
                            if (h.type == HT::Cancel) {
                                m_cancelsWin.cancelSel.outer       = (int)h.groupOuter;
                                m_cancelsWin.cancelSel.inner       = (int)B;
                                m_cancelsWin.cancelSel.scrollOuter = true;
                            } else {
                                m_cancelsWin.groupCancelSel.outer       = (int)h.groupOuter;
                                m_cancelsWin.groupCancelSel.inner       = (int)B;
                                m_cancelsWin.groupCancelSel.scrollOuter = true;
                            }
                            m_cancelsWin.open         = true;
                            m_cancelsWin.pendingFocus = true;
                            m_cancelsWin.pendingTab   = (h.type == HT::Cancel) ? 0 : 1;
                        }

                        if (!h.owningMoves.empty()) {
                            ImGui::Indent(16.0f);
                            ImGui::TextDisabled("-> Referenced Move :");
                            for (int mi : h.owningMoves) {
                                const std::string& dname = (mi >= 0 && mi < (int)m_data.moves.size())
                                                           ? m_data.moves[mi].displayName : "?";
                                ImGui::Text("    - %s", dname.c_str());
                                ImGui::SameLine();
                                char mvGoId[32]; snprintf(mvGoId, sizeof(mvGoId), "Go >##rfmv%d_%d", ri, mi);
                                if (ImGui::SmallButton(mvGoId)) {
                                    m_selectedIdx = mi;
                                    m_moveListScrollPending = true;
                                }
                            }
                            ImGui::Unindent(16.0f);
                        }
                    }
                }

                ImGui::EndChild();
            }

            ImGui::EndTabItem();
        }

        // ---- Projectile: which property lists (0x827b) and moves fire a projectile ----
        if (ImGui::BeginTabItem("Projectile", nullptr, rfPendingTab == 1 ? ImGuiTabItemFlags_SetSelected : 0))
        {
            ImGui::SetNextItemWidth(200.0f);
            bool doFind = ImGui::InputText("##rfprojinput", m_refFinder.projBuf, sizeof(m_refFinder.projBuf),
                                           ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal);
            ImGui::SameLine();
            doFind |= ImGui::Button("Find##rfprojfind");
            doFind |= m_refFinder.projAutoFind;
            m_refFinder.projAutoFind = false;

            if (doFind)
            {
                m_refFinder.projResults.clear();
                m_refFinder.projSearched = true;
                m_refFinder.projTarget   = -1;
                char* end = nullptr;
                long v = strtol(m_refFinder.projBuf, &end, 10);
                if (end != m_refFinder.projBuf && v >= 0 && (size_t)v < m_data.projectileBlock.size())
                    m_refFinder.projTarget = (int)v;

                if (m_refFinder.projTarget >= 0)
                {
                    const uint32_t tgt    = (uint32_t)m_refFinder.projTarget;
                    const uint32_t reqEnd = (uint32_t)GameStatic::Get().data.reqListEnd;
                    const std::vector<ParsedExtraProp>* blocks[3] = {
                        &m_data.extraPropBlock, &m_data.startPropBlock, &m_data.endPropBlock };
                    for (int li = 0; li < 3; ++li)
                    {
                        const auto& blk = *blocks[li];
                        uint32_t g = 0, gStart = 0;
                        for (uint32_t i = 0; i < (uint32_t)blk.size(); ++i) {
                            const auto& e = blk[i];
                            const bool term = (li == 0) ? (e.type == 0 && e.id == 0) : (e.id == reqEnd);
                            if (term) { ++g; gStart = i + 1; continue; }
                            if (e.id == kPropProjectileSpawn && e.value == tgt)
                                m_refFinder.projResults.push_back({ li, i, g, gStart, {} });
                        }
                    }
                    for (auto& h : m_refFinder.projResults)
                        for (int mi = 0; mi < (int)m_data.moves.size(); ++mi) {
                            const auto& mv = m_data.moves[mi];
                            const uint32_t idx = h.list == 0 ? mv.extra_prop_idx
                                               : h.list == 1 ? mv.start_prop_idx : mv.end_prop_idx;
                            if (idx == h.groupFirst) h.owningMoves.push_back(mi);
                        }
                }
            }

            ImGui::Separator();

            if (!m_refFinder.projSearched)
                ImGui::TextDisabled("Enter a projectile index and press Find.");
            else if (m_refFinder.projTarget < 0)
                ImGui::TextDisabled("Invalid input.");
            else if (m_refFinder.projResults.empty())
                ImGui::TextDisabled("No property 0x827b fires projectile #%d.", m_refFinder.projTarget);
            else
            {
                ImGui::BeginChild("##rfprojresults", ImVec2(0.0f, 0.0f), false);
                static const char* kListName[3] = { "Extra Property", "Start Property", "End Property" };
                int lastList = -1;
                for (int ri = 0; ri < (int)m_refFinder.projResults.size(); ++ri)
                {
                    const auto& h = m_refFinder.projResults[ri];
                    if (h.list != lastList) {
                        if (lastList >= 0) ImGui::Spacing();
                        ImGui::TextDisabled("--- %ss ---", kListName[h.list]);
                        lastList = h.list;
                    }
                    const uint32_t A = h.groupFirst, B = h.blockIdx - h.groupFirst, C = h.blockIdx;
                    ImGui::Text("  %s List ID : %u | Item Idx : %u | Absolute ID : %u", kListName[h.list], A, B, C);
                    ImGui::SameLine();
                    char goId[32]; snprintf(goId, sizeof(goId), "Go >##rfpjgo%d", ri);
                    if (ImGui::SmallButton(goId))
                    {
                        TwoLevelSel& s = h.list == 0 ? m_propertiesWin.epSel
                                       : h.list == 1 ? m_propertiesWin.spSel : m_propertiesWin.npSel;
                        s.outer = (int)h.groupOuter; s.inner = (int)B; s.scrollOuter = true;
                        m_propertiesWin.open         = true;
                        m_propertiesWin.pendingFocus = true;
                        m_propertiesWin.pendingTab   = h.list;
                    }
                    if (!h.owningMoves.empty()) {
                        ImGui::Indent(16.0f);
                        ImGui::TextDisabled("-> Referenced Move :");
                        for (int mi : h.owningMoves) {
                            ImGui::Text("    - %s", m_data.moves[mi].displayName.c_str());
                            ImGui::SameLine();
                            char mvGoId[40]; snprintf(mvGoId, sizeof(mvGoId), "Go >##rfpjmv%d_%d", ri, mi);
                            if (ImGui::SmallButton(mvGoId)) { m_selectedIdx = mi; m_moveListScrollPending = true; }
                        }
                        ImGui::Unindent(16.0f);
                    }
                }
                ImGui::EndChild();
            }

            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    ImGui::End();
}

// =============================================================
//  RenderCommandCreator
//  Modal popup for building cancel command values visually.
// =============================================================

// -------------------------------------------------------------
//  Command label helpers
// -------------------------------------------------------------

static void FillBtnStr(char* dst, int dstSz, uint64_t mask)
{
    static const char*   kBtnNames[] = { "1","2","3","4","H","SS","RA" };
    static const uint64_t kBtnBits[] = { 1,   2,  4,  8, 16,  32,  64 };
    bool first = true;
    for (int i = 0; i < 7; ++i) {
        if (mask & kBtnBits[i]) {
            int len = (int)strlen(dst);
            snprintf(dst + len, dstSz - len, "%s%s", first ? "" : "+", kBtnNames[i]);
            first = false;
        }
    }
}

// Converts a full 64-bit cancel command to a short human-readable label.
// Tries exact LabelDB match first, then decomposes direction + button bits.
static void CmdToLabel(char* out, int outSz, uint64_t cmd)
{
    const char* exact = LabelDB::Get().Cmd(cmd);
    if (exact) { snprintf(out, outSz, "%s", exact); return; }

    // Button lanes in hi32: pressed<<0, held<<9, released<<18
    uint64_t dirBits = cmd & 0x3FEULL;
    uint64_t pressed = (cmd >> 32) & 0x7F;
    uint64_t held    = (cmd >> 41) & 0x7F;
    uint64_t rel     = (cmd >> 50) & 0x7F;

    char dirBuf[16] = "Any";
    if (dirBits) {
        const char* dl = LabelDB::Get().Cmd(dirBits);
        if (dl) snprintf(dirBuf, sizeof(dirBuf), "%s", dl);
        else    snprintf(dirBuf, sizeof(dirBuf), "0x%llX", (unsigned long long)dirBits);
    }

    char pressBuf[32] = {}; FillBtnStr(pressBuf, sizeof(pressBuf), pressed);
    char heldBuf[32]  = {}; FillBtnStr(heldBuf,  sizeof(heldBuf),  held);
    char relBuf[32]   = {}; FillBtnStr(relBuf,   sizeof(relBuf),   rel);

    snprintf(out, outSz, "%s", dirBuf);
    if (pressBuf[0]) { int l = (int)strlen(out); snprintf(out+l, outSz-l, "+%s",   pressBuf); }
    if (heldBuf[0])  { int l = (int)strlen(out); snprintf(out+l, outSz-l, " h:%s", heldBuf);  }
    if (relBuf[0])   { int l = (int)strlen(out); snprintf(out+l, outSz-l, " r:%s", relBuf);   }
}

static constexpr uint64_t kCCModeMask    = 0xFF00000000000000ULL;
static constexpr uint64_t kCCModeReg     = 0x4000000000000000ULL;
static constexpr uint64_t kCCModePartial = 0x2000000000000000ULL;
static constexpr uint64_t kCCModeDirOnly = 0x8000000000000000ULL;
static constexpr uint64_t kCCDirMask     = 0x00000000000003FEULL;
// Button lanes: pressed @32, held @41 (<<9), released @50 (<<18)
static constexpr uint64_t kCCBtnMaskAll  =
    (uint64_t(0x7F) << 32) | (uint64_t(0x7F) << 41) | (uint64_t(0x7F) << 50);

void MovesetEditorWindow::RenderCommandCreator()
{
    if (!m_cmdCreator.pendingOpen && !m_cmdCreator.open) return;

    // Resolve target viewport
    ImGuiViewport* vp = nullptr;
    if (m_cmdCreator.callerViewportId)
        vp = ImGui::FindViewportByID(m_cmdCreator.callerViewportId);
    if (!vp && m_viewportId)
        vp = ImGui::FindViewportByID(m_viewportId);
    if (!vp) vp = ImGui::GetMainViewport();
    const ImVec2 vpCenter(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f);

    // 1×1 invisible host window on the correct viewport
    constexpr ImGuiWindowFlags kHostF =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoDocking  | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoScrollbar| ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBackground |
        ImGuiWindowFlags_NoMouseInputs;
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x - 100.f, vp->Pos.y - 100.f));
    ImGui::SetNextWindowSize(ImVec2(1.f, 1.f));
    std::string hostId   = WinId("##cc_host");
    std::string popupId  = WinId("Command Creator##cc");
    ImGui::Begin(hostId.c_str(), nullptr, kHostF);

    if (m_cmdCreator.pendingOpen) {
        ImGui::OpenPopup(popupId.c_str());
        m_cmdCreator.pendingOpen = false;
        m_cmdCreator.open        = true;
    }

    ImGui::SetNextWindowSize(ImVec2(530.f, 670.f), ImGuiCond_Always);
    ImGui::SetNextWindowPos(vpCenter, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    bool keepOpen = true;
    bool popupVis = ImGui::BeginPopupModal(popupId.c_str(), &keepOpen,
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings);

    if (!popupVis) {
        if (!keepOpen) m_cmdCreator.open = false;
        ImGui::End(); // host window
        return;
    }
    if (!keepOpen) {
        m_cmdCreator.open = false;
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        ImGui::End(); // host window
        return;
    }

    uint64_t&    val  = m_cmdCreator.value;
    ImGuiStyle&  sty  = ImGui::GetStyle();
    const ImVec4 kGreen (0.20f, 1.00f, 0.40f, 1.0f);
    const ImVec4 kBlue  (0.40f, 0.80f, 1.00f, 1.0f);
    const ImVec4 kPurple(0.50f, 0.15f, 0.80f, 1.0f);
    const ImVec4 kBtnOn (0.15f, 0.35f, 0.70f, 1.0f);

    // ---- Standalone banner ----
    if (!m_cmdCreator.target) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.25f, 0.15f, 0.0f, 1.0f));
        if (ImGui::BeginChild("##cc_banner", ImVec2(-1, 42), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4);
            ImGui::TextColored(ImVec4(1.f, 0.85f, 0.f, 1.f), "Standalone Mode:");
            ImGui::SameLine();
            ImGui::TextUnformatted("Clicking \"Save\" will copy the command value to your clipboard.");
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    // ---- Raw value display ----
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.10f, 0.10f, 0.12f, 1.0f));
    if (ImGui::BeginChild("##cc_hdr", ImVec2(-1, 98), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
        float avail = ImGui::GetContentRegionAvail().x;

        // "RAW VALUE (HEX)" left, "Mode: 0xXX" right
        ImGui::TextDisabled("RAW VALUE (HEX)");
        uint8_t modeByte = (uint8_t)(val >> 56);
        char modeBuf[16]; snprintf(modeBuf, sizeof(modeBuf), "Mode: 0x%02X", modeByte);
        float modeW = ImGui::CalcTextSize(modeBuf).x;
        ImGui::SameLine(avail - modeW);
        ImGui::TextDisabled("%s", modeBuf);

        // Editable hex (green, centered)
        char hexBuf[20]; snprintf(hexBuf, sizeof(hexBuf), "%016llX", (unsigned long long)val);
        float hexW = 300.0f;
        ImGui::SetCursorPosX((avail - hexW) * 0.5f + sty.WindowPadding.x);
        ImGui::PushStyleColor(ImGuiCol_Text, kGreen);
        ImGui::SetNextItemWidth(hexW);
        if (ImGui::InputText("##cc_hexinput", hexBuf, sizeof(hexBuf),
            ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_AutoSelectAll))
            val = (uint64_t)strtoull(hexBuf, nullptr, 16);
        ImGui::PopStyleColor();

        // Decimal
        char decBuf[40]; snprintf(decBuf, sizeof(decBuf), "Decimal: %llu", (unsigned long long)val);
        float decW = ImGui::CalcTextSize(decBuf).x;
        ImGui::SetCursorPosX((avail - decW) * 0.5f + sty.WindowPadding.x);
        ImGui::TextDisabled("%s", decBuf);

        // Command label
        const char* cmdLbl = LabelDB::Get().Cmd(val);
        char cmdLblBuf[64]; snprintf(cmdLblBuf, sizeof(cmdLblBuf), "Command: %s", cmdLbl ? cmdLbl : "Any");
        float cmdLblW = ImGui::CalcTextSize(cmdLblBuf).x;
        ImGui::SetCursorPosX((avail - cmdLblW) * 0.5f + sty.WindowPadding.x);
        ImGui::TextColored(kBlue, "%s", cmdLblBuf);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::Spacing();

    // ---- Main content area (tabs), leave room for footer ----
    const float footerH = ImGui::GetFrameHeight() + sty.ItemSpacing.y * 2 + sty.WindowPadding.y;
    if (ImGui::BeginChild("##cc_main", ImVec2(-1, ImGui::GetContentRegionAvail().y - footerH),
        false, ImGuiWindowFlags_NoScrollbar))
    {
        if (ImGui::BeginTabBar("##cc_tabs"))
        {
            // =================== LINEAR INPUT ===================
            if (ImGui::BeginTabItem("Linear Input"))
            {
                if (ImGui::BeginChild("##cc_linear", ImVec2(-1, -1), false))
                {
                    // Input Mode
                    ImGui::TextUnformatted("INPUT MODE");
                    ImGui::Spacing();
                    struct ModeOpt { const char* label; const char* hexStr; uint64_t bits; };
                    static const ModeOpt kModes[3] = {
                        { "Regular",        "(0x40)", kCCModeReg     },
                        { "Partial",        "(0x20)", kCCModePartial },
                        { "Direction Only", "(0x80)", kCCModeDirOnly },
                    };
                    float modeW3 = (ImGui::GetContentRegionAvail().x - sty.ItemSpacing.x * 2) / 3.0f;
                    uint64_t curMode = val & kCCModeMask;
                    for (int m = 0; m < 3; ++m) {
                        if (m > 0) ImGui::SameLine();
                        bool active = (curMode == kModes[m].bits);
                        if (active) ImGui::PushStyleColor(ImGuiCol_Button, kPurple);
                        char bid[32]; snprintf(bid, sizeof(bid), "%s\n%s##mode%d",
                            kModes[m].label, kModes[m].hexStr, m);
                        if (ImGui::Button(bid, ImVec2(modeW3, 42)))
                            val = (val & ~kCCModeMask) | kModes[m].bits;
                        if (active) ImGui::PopStyleColor();
                    }
                    ImGui::TextDisabled("Select a mode to define strictness.");
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();

                    // Direction + Buttons side by side
                    float colW = (ImGui::GetContentRegionAvail().x - sty.ItemSpacing.x) * 0.5f;

                    // Direction column
                    ImGui::BeginGroup();
                    ImGui::TextColored(kBlue, "Direction");
                    {
                        float cx = ImGui::GetCursorPosX() + colW
                                   - ImGui::CalcTextSize("Clear").x
                                   - sty.FramePadding.x * 2 - sty.ItemSpacing.x;
                        ImGui::SameLine(cx);
                    }
                    if (ImGui::SmallButton("Clear##dirclr")) val &= ~uint64_t(0xFFFFFFFF); // clear all low-32 bits (dir + any preset range)
                    ImGui::Separator();
                    ImGui::Spacing();

                    struct DirDef { const char* lbl; uint64_t bit; };
                    static const DirDef kDirGrid[3][3] = {
                        {{"ub",0x80ULL},  {"u", 0x100ULL}, {"uf",0x200ULL}},
                        {{"b", 0x10ULL},  {"n", 0x020ULL}, {"f", 0x040ULL}},
                        {{"db",0x02ULL},  {"d", 0x004ULL}, {"df",0x008ULL}},
                    };
                    float dirBtnW = (colW - sty.ItemSpacing.x * 2) / 3.0f;
                    float dirBtnH = dirBtnW * 0.65f;
                    for (int row = 0; row < 3; ++row) {
                        for (int col = 0; col < 3; ++col) {
                            if (col > 0) ImGui::SameLine();
                            const DirDef& de = kDirGrid[row][col];
                            bool on = (val & de.bit) != 0;
                            if (on) ImGui::PushStyleColor(ImGuiCol_Button, kBtnOn);
                            char bid[16]; snprintf(bid, sizeof(bid), "%s##d%d%d", de.lbl, row, col);
                            if (ImGui::Button(bid, ImVec2(dirBtnW, dirBtnH))) {
                                if (on) val &= ~de.bit; else val |= de.bit;
                            }
                            if (on) ImGui::PopStyleColor();
                        }
                    }
                    ImGui::EndGroup();
                    ImGui::SameLine();

                    // Buttons column (disabled in Direction Only mode)
                    bool dirOnly = (val & kCCModeMask) == kCCModeDirOnly;
                    ImGui::BeginDisabled(dirOnly);
                    ImGui::BeginGroup();
                    ImGui::TextColored(ImVec4(1.f, 0.4f, 0.4f, 1.f), "Buttons");
                    {
                        float cx = ImGui::GetCursorPosX() + colW
                                   - ImGui::CalcTextSize("Clear").x
                                   - sty.FramePadding.x * 2 - sty.ItemSpacing.x;
                        ImGui::SameLine(cx);
                    }
                    if (ImGui::SmallButton("Clear##btnclr")) val &= ~kCCBtnMaskAll;
                    ImGui::Separator();
                    ImGui::Spacing();

                    struct BtnDef { const char* lbl; uint64_t bit; };
                    static const BtnDef kBtns[7] = {
                        {"1",0x01},{"2",0x02},{"3",0x04},{"4",0x08},
                        {"H",0x10},{"SS",0x20},{"RA",0x40},
                    };
                    static const int   kShifts[3]    = { 32, 41, 50 };
                    static const char* kSecLbls[3]   = { "PRESSED","HELD","RELEASED" };

                    float smBtnW = (colW - sty.ItemSpacing.x * 4) / 5.0f;
                    for (int s = 0; s < 3; ++s) {
                        ImGui::TextDisabled("%s", kSecLbls[s]);
                        int shift = kShifts[s];
                        for (int b = 0; b < 5; ++b) {
                            if (b > 0) ImGui::SameLine();
                            bool on = ((val >> shift) & kBtns[b].bit) != 0;
                            if (on) ImGui::PushStyleColor(ImGuiCol_Button, kBtnOn);
                            char bid[16]; snprintf(bid, sizeof(bid), "%s##b%d%d", kBtns[b].lbl, s, b);
                            if (ImGui::Button(bid, ImVec2(smBtnW, 0))) {
                                uint64_t mask = uint64_t(kBtns[b].bit) << shift;
                                if (on) val &= ~mask; else val |= mask;
                            }
                            if (on) ImGui::PopStyleColor();
                        }
                        for (int b = 5; b < 7; ++b) {
                            if (b > 5) ImGui::SameLine();
                            bool on = ((val >> shift) & kBtns[b].bit) != 0;
                            if (on) ImGui::PushStyleColor(ImGuiCol_Button, kBtnOn);
                            char bid[16]; snprintf(bid, sizeof(bid), "%s##b%d%d", kBtns[b].lbl, s, b);
                            if (ImGui::Button(bid, ImVec2(smBtnW * 1.6f, 0))) {
                                uint64_t mask = uint64_t(kBtns[b].bit) << shift;
                                if (on) val &= ~mask; else val |= mask;
                            }
                            if (on) ImGui::PopStyleColor();
                        }
                        if (s < 2) ImGui::Spacing();
                    }
                    ImGui::EndGroup();
                    ImGui::EndDisabled();
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            // =================== PRESETS ===================
            if (ImGui::BeginTabItem("Presets"))
            {
                if (ImGui::BeginChild("##cc_presets", ImVec2(-1, -1), false))
                {
                    struct CmdPreset { const char* name; const char* hexStr; uint64_t value; };
                    static const CmdPreset kPresets[] = {
                        { "End of List (EOL)",  "0x8000", 0x8000ULL },
                        { "Double Tap F",       "0x8001", 0x8001ULL },
                        { "Double Tap B",       "0x8002", 0x8002ULL },
                        { "Double Tap F (Alt)", "0x8003", 0x8003ULL },
                        { "Double Tap B (Alt)", "0x8004", 0x8004ULL },
                        { "Double Tap U",       "0x8005", 0x8005ULL },
                        { "Double Tap D",       "0x8006", 0x8006ULL },
                        { "Double Tap UF",      "0x8007", 0x8007ULL },
                        { "Double Tap DB",      "0x8008", 0x8008ULL },
                        { "Double Tap UB",      "0x8009", 0x8009ULL },
                        { "Double Tap DF",      "0x800A", 0x800AULL },
                        { "Group Cancel Start", "0x8012", 0x8012ULL },
                        { "Group Cancel End",   "0x8013", 0x8013ULL },
                    };
                    static const int kPresetCount = (int)(sizeof(kPresets) / sizeof(kPresets[0]));

                    float cardW = (ImGui::GetContentRegionAvail().x - sty.ItemSpacing.x) * 0.5f;
                    for (int i = 0; i < kPresetCount; ++i) {
                        if (i % 2 != 0) ImGui::SameLine();
                        bool selected = (val == kPresets[i].value);
                        ImGui::PushID(i + 1000);
                        ImGui::PushStyleColor(ImGuiCol_ChildBg,
                            selected ? ImVec4(0.10f, 0.28f, 0.10f, 1.0f)
                                     : ImVec4(0.14f, 0.14f, 0.14f, 1.0f));
                        if (ImGui::BeginChild("##preset_card", ImVec2(cardW, 52), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
                            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4);
                            ImGui::TextUnformatted(kPresets[i].name);
                            ImGui::TextDisabled("%s", kPresets[i].hexStr);
                        }
                        ImGui::EndChild();
                        if (ImGui::IsItemClicked()) val = kPresets[i].value;
                        ImGui::PopStyleColor();
                        ImGui::PopID();
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            // =================== INPUT SEQUENCES ===================
            if (ImGui::BeginTabItem("Input Sequences"))
            {
                if (ImGui::BeginChild("##cc_inseq", ImVec2(-1, -1), false))
                {
                    ImGui::TextWrapped(
                        "Select an Input Sequence from the list below. "
                        "This will set the command to reference the sequence index.");
                    ImGui::Spacing();

                    uint32_t seqBase = GameStatic::Get().data.inputSeqStart;
                    const std::vector<ParsedInputSequence>& seqs   = m_data.inputSequenceBlock;
                    const std::vector<ParsedInput>&         inputs = m_data.inputBlock;

                    if (seqs.empty()) {
                        ImGui::TextDisabled("No input sequences in this moveset.");
                    } else {
                        for (size_t i = 0; i < seqs.size(); ++i) {
                            const ParsedInputSequence& seq = seqs[i];
                            uint64_t seqCmd = (uint64_t)(seqBase + (uint32_t)i);
                            bool selected   = (val == seqCmd);

                            // Build "step > step" description
                            char desc[256] = {};
                            int  descLen   = 0;
                            if (seq.input_start_idx != 0xFFFFFFFF) {
                                for (uint16_t k = 0; k < seq.input_amount && k < 8; ++k) {
                                    uint32_t idx = seq.input_start_idx + k;
                                    if (idx >= (uint32_t)inputs.size()) break;
                                    char lbl[48] = {};
                                    CmdToLabel(lbl, sizeof(lbl), inputs[idx].command);
                                    char step[56];
                                    snprintf(step, sizeof(step), "%s%s", k > 0 ? " > " : "", lbl);
                                    int sl = (int)strlen(step);
                                    if (descLen + sl < (int)sizeof(desc) - 1) {
                                        memcpy(desc + descLen, step, sl);
                                        descLen += sl;
                                    }
                                }
                            }
                            if (descLen == 0) snprintf(desc, sizeof(desc), "(empty)");

                            ImGui::PushID((int)i + 2000);
                            ImGui::PushStyleColor(ImGuiCol_ChildBg,
                                selected ? ImVec4(0.10f, 0.25f, 0.10f, 1.0f)
                                         : ImVec4(0.12f, 0.12f, 0.12f, 1.0f));
                            if (ImGui::BeginChild("##seq_row", ImVec2(-1, 32), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
                                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6);
                                ImGui::TextColored(kGreen, "#%d", (int)i);
                                ImGui::SameLine(48);
                                ImGui::TextDisabled("0x%04X", (unsigned)(seqBase + i));
                                ImGui::SameLine(110);
                                ImGui::TextColored(kGreen, "%s", desc);
                            }
                            ImGui::EndChild();
                            if (ImGui::IsItemClicked()) val = seqCmd;
                            ImGui::PopStyleColor();
                            ImGui::PopID();
                        }
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }
    }
    ImGui::EndChild(); // ##cc_main

    // ---- Footer ----
    ImGui::Separator();
    float saveBtnW   = 130.0f;
    float cancelBtnW = 80.0f;
    float btnX = ImGui::GetContentRegionAvail().x - saveBtnW - cancelBtnW - sty.ItemSpacing.x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + btnX);
    if (ImGui::Button("Cancel##cc_cancel", ImVec2(cancelBtnW, 0))) {
        m_cmdCreator.open = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button,        ImVec4(0.15f, 0.40f, 0.90f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.25f, 0.55f, 1.00f, 1.0f));
    if (ImGui::Button("Save Command##cc_save", ImVec2(saveBtnW, 0))) {
        if (m_cmdCreator.target) {
            *m_cmdCreator.target = val;
            if (m_cmdCreator.dirtyFlag) *m_cmdCreator.dirtyFlag = true;
        } else {
            char clip[22]; snprintf(clip, sizeof(clip), "0x%016llX", (unsigned long long)val);
            ImGui::SetClipboardText(clip);
        }
        m_cmdCreator.open = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor(2);

    ImGui::EndPopup();
    ImGui::End(); // host window
}
