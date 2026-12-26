/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include "PatchBankManager.h"
#if __has_include("SuiteToolbar.h")
#include "SuiteToolbar.h"
#else
#include <juce_gui_basics/juce_gui_basics.h>

namespace suite
{
struct ToolbarTheme
{
    juce::Colour bg{0xff14161a};
    juce::Colour border{0xff2a2e36};
    juce::Colour surface{0xff1d2026};
    juce::Colour ink{0xfff1f3f5};
    juce::Colour muted{0xff949ba6};
    juce::Colour accent{0xffd9483b};
    juce::Colour ok{0xff44d482};
    juce::Colour warn{0xfff2b441};
    juce::Colour clip{0xffe63946};
};

template <typename Control>
struct NoMenuClick final : Control
{
    using Control::Control;
    static bool isMenuClick(const juce::MouseEvent &e) noexcept
    {
        return e.mods.isPopupMenu() || e.mods.isAltDown();
    }
    void mouseDown(const juce::MouseEvent &e) override
    {
        menuGesture_ = isMenuClick(e);
        if (!menuGesture_)
            Control::mouseDown(e);
    }
    void mouseDrag(const juce::MouseEvent &e) override
    {
        if (!menuGesture_)
            Control::mouseDrag(e);
    }
    void mouseUp(const juce::MouseEvent &e) override
    {
        if (!menuGesture_)
            Control::mouseUp(e);
    }
    void mouseDoubleClick(const juce::MouseEvent &e) override
    {
        if (!isMenuClick(e))
            Control::mouseDoubleClick(e);
    }
    bool menuGesture_ = false;
};
} // namespace suite
#endif

#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace suite
{

// Unified 3-pane Commercial Patch & Bank Browser overlay/drawer.
// Left: All/Favorites/Recents + Banks (reorder, MIDI Bank Select, CRUD) + Cartridges + External Sources + Playlists.
// Center: Search + Category + Dynamic Tags + Sort + Show Init + Favs + No Dups + Auto-Audition + Patch List.
// Right: Metadata Inspector (Author, Notes, Tags) + CRUD (Save, Save As, Revert, Init, Mutate,
//        Copy/Paste, Set Default, Import/Export .syx/.mid/.fxp/.zip).
class PatchBrowserComponent final : public juce::Component,
                                    private juce::ListBoxModel
{
public:
    struct Callbacks
    {
        std::function<void(const PatchRecord &)> onLoadPatch;
        std::function<void()> onAutoAudition;
        std::function<void()> onStopAudition;
        std::function<void(const juce::String &name, const juce::String &category)> onSavePatch;
        std::function<void(const juce::String &name, const juce::String &category)> onSavePatchAs;
        std::function<void()> onRevertPatch;
        std::function<void()> onInitPatch;
        std::function<void(float amount01)> onMutatePatch;
        std::function<void()> onCopyPatch;
        std::function<void()> onPastePatch;
        std::function<void()> onImportFiles;
        std::function<void()> onExportSyx;
        std::function<void()> onExportZip;
        std::function<void(const juce::String &bankName)> onCreateUserBank;
        std::function<void(const juce::String &bankId, const juce::String &newName)> onRenameUserBank;
        std::function<void(const juce::String &bankId)> onDuplicateUserBank;
        std::function<void(const juce::String &bankId)> onDeleteUserBank;
        std::function<void(const juce::String &slotId)> onLoadCartridge;
        std::function<void()> onClose;
        std::function<void()> onRescan;
        std::function<void(const juce::File &folder)> onAddExternalFolder;
        std::function<void(const juce::File &file)> onAddExternalFile;
        std::function<void(const juce::String &sourceIdOrPath)> onRemoveExternalSource;
        std::function<void(const juce::String &bankId, int msb, int lsb)> onMidiBankChanged;
        std::function<void(const juce::File &path)> onRevealPath;
    };

    PatchBrowserComponent(PatchBankManager &manager, Callbacks cb)
        : manager_(manager), cb_(std::move(cb))
    {
        setTitle("Patch and Bank Browser");
        setDescription("Browse, search, favorite, tag, sort, organize, connect sources, import, and export patches and banks");
        setWantsKeyboardFocus(true);

        addAndMakeVisible(closeBtn_);
        closeBtn_.setButtonText("Close");
        closeBtn_.onClick = [this]() { closeBrowser(); };

        // Search & Filter controls
        searchBox_.setTitle("Search Patches");
        searchBox_.setTextToShowWhenEmpty("Search name, bank, tag, author, notes...", juce::Colours::grey);
        searchBox_.onTextChange = [this]() {
            filter_.searchText = searchBox_.getText();
            refreshFilteredList();
        };
        searchBox_.onEscapeKey = [this]() { closeBrowser(); };
        addAndMakeVisible(searchBox_);

        catBox_.setTitle("Category Filter");
        catBox_.onChange = [this]() {
            filter_.category = catBox_.getText();
            refreshFilteredList();
        };
        addAndMakeVisible(catBox_);
        rebuildCategoryCombo();

        saveCatBox_.setTitle("Patch Category");
        addChildComponent(saveCatBox_);

        tagBox_.setTitle("Tag Filter");
        tagBox_.onChange = [this]() {
            filter_.requiredTags.clear();
            if (tagBox_.getSelectedId() > 1)
                filter_.requiredTags.add(tagBox_.getText());
            refreshFilteredList();
        };
        addAndMakeVisible(tagBox_);
        refreshTagCombo();

        sortBox_.setTitle("Sort Patches");
        sortBox_.addItem("Default", static_cast<int>(PatchSort::Default) + 1);
        sortBox_.addItem("Name A-Z", static_cast<int>(PatchSort::NameAsc) + 1);
        sortBox_.addItem("Name Z-A", static_cast<int>(PatchSort::NameDesc) + 1);
        sortBox_.addItem("Category", static_cast<int>(PatchSort::CategoryAsc) + 1);
        sortBox_.addItem("Bank", static_cast<int>(PatchSort::BankAsc) + 1);
        sortBox_.setSelectedId(1, juce::dontSendNotification);
        sortBox_.onChange = [this]() {
            filter_.sort = static_cast<PatchSort>(std::max(0, sortBox_.getSelectedId() - 1));
            refreshFilteredList();
        };
        addAndMakeVisible(sortBox_);

        showInitBtn_.setButtonText("Show Init");
        showInitBtn_.setTooltip("Show or hide Init / Empty template patches (hidden by default)");
        showInitBtn_.setClickingTogglesState(true);
        showInitBtn_.setToggleState(false, juce::dontSendNotification);
        filter_.hideInit = true;
        showInitBtn_.onClick = [this]() {
            filter_.hideInit = !showInitBtn_.getToggleState();
            refreshFilteredList();
        };
        addAndMakeVisible(showInitBtn_);

        favOnlyBtn_.setButtonText("Favs");
        favOnlyBtn_.setTooltip("Show only starred favorites");
        favOnlyBtn_.setClickingTogglesState(true);
        favOnlyBtn_.onClick = [this]() {
            favoritesViaNav_ = false;
            filter_.favoritesOnly = favOnlyBtn_.getToggleState();
            refreshFilteredList();
        };
        addAndMakeVisible(favOnlyBtn_);

        hideDupBtn_.setButtonText("No Dups");
        hideDupBtn_.setTooltip("Hide duplicate patches with identical content hash");
        hideDupBtn_.setClickingTogglesState(true);
        hideDupBtn_.onClick = [this]() {
            filter_.hideDuplicates = hideDupBtn_.getToggleState();
            refreshFilteredList();
        };
        addAndMakeVisible(hideDupBtn_);

        auditionBtn_.setButtonText("Audition");
        auditionBtn_.setTooltip("Auto-audition note/chord when selecting a patch");
        auditionBtn_.setClickingTogglesState(true);
        addAndMakeVisible(auditionBtn_);

        // Left pane: Optional Import Bank CTA + Banks / Sources / Playlists list
        importBankBtn_.onClick = [this]() { if (cb_.onImportFiles) cb_.onImportFiles(); };
        addChildComponent(importBankBtn_);

        bankModel_.owner = this;
        bankList_.setModel(&bankModel_);
        bankList_.setRowHeight(24);
        addAndMakeVisible(bankList_);

        bankUpBtn_.setButtonText("Up");
        bankUpBtn_.setTooltip("Move selected bank up (reorder persisted)");
        bankUpBtn_.onClick = [this]() { reorderSelectedBank(-1); };
        addAndMakeVisible(bankUpBtn_);

        bankDownBtn_.setButtonText("Dn");
        bankDownBtn_.setTooltip("Move selected bank down (reorder persisted)");
        bankDownBtn_.onClick = [this]() { reorderSelectedBank(1); };
        addAndMakeVisible(bankDownBtn_);

        addBankBtn_.setButtonText("+Bank");
        addBankBtn_.setTooltip("Create a new user bank folder");
        addBankBtn_.onClick = [this]() { promptNewBank(); };
        addAndMakeVisible(addBankBtn_);

        addPlaylistBtn_.setButtonText("+List");
        addPlaylistBtn_.setTooltip("Create a new stage setlist / playlist");
        addPlaylistBtn_.onClick = [this]() { promptNewPlaylist(); };
        addAndMakeVisible(addPlaylistBtn_);

        renBankBtn_.setButtonText("Ren");
        renBankBtn_.setTooltip("Rename selected user bank");
        renBankBtn_.onClick = [this]() { promptRenameBank(); };
        addAndMakeVisible(renBankBtn_);

        dupBankBtn_.setButtonText("Dup");
        dupBankBtn_.setTooltip("Duplicate selected user bank");
        dupBankBtn_.onClick = [this]() { duplicateSelectedBank(); };
        addAndMakeVisible(dupBankBtn_);

        delBankBtn_.setButtonText("Del");
        delBankBtn_.setTooltip("Delete selected user bank");
        delBankBtn_.onClick = [this]() { deleteSelectedBank(); };
        addAndMakeVisible(delBankBtn_);

        midiBankBtn_.setButtonText("CC");
        midiBankBtn_.setTooltip("Assign MIDI Bank Select (CC0 MSB / CC32 LSB) to selected bank");
        midiBankBtn_.onClick = [this]() { promptMidiBankAssignment(); };
        addAndMakeVisible(midiBankBtn_);

        addFolderBtn_.setButtonText("+Dir");
        addFolderBtn_.setTooltip("Connect an external patch library folder (subfolders & .zip scanned non-destructively)");
        addFolderBtn_.onClick = [this]() { promptAddExternalFolder(); };
        addAndMakeVisible(addFolderBtn_);

        addFileBtn_.setButtonText("+File");
        addFileBtn_.setTooltip("Connect an external patch bank file or .zip archive (non-destructive)");
        addFileBtn_.onClick = [this]() { promptAddExternalFile(); };
        addAndMakeVisible(addFileBtn_);

        removeSrcBtn_.setButtonText("Rem");
        removeSrcBtn_.setTooltip("Disconnect selected external source (leaves files untouched on disk)");
        removeSrcBtn_.onClick = [this]() { removeSelectedExternalSource(); };
        addAndMakeVisible(removeSrcBtn_);

        rescanBtn_.setButtonText("Scan");
        rescanBtn_.setTooltip("Rescan user bank folders, .zip archives, and connected external sources");
        rescanBtn_.onClick = [this]() {
            if (cb_.onRescan)
                cb_.onRescan();
            reload();
        };
        addAndMakeVisible(rescanBtn_);

        revealBtn_.setButtonText("Show");
        revealBtn_.setTooltip("Reveal selected bank or source location in File Explorer / Finder");
        revealBtn_.onClick = [this]() { revealSelectedRow(); };
        addAndMakeVisible(revealBtn_);

        // Center pane: Patch list
        patchList_.setModel(this);
        patchList_.setRowHeight(26);
        addAndMakeVisible(patchList_);

        // Right pane: Metadata & Actions
        nameEdit_.setTextToShowWhenEmpty("Patch Name", juce::Colours::grey);
        authorEdit_.setTextToShowWhenEmpty("Author", juce::Colours::grey);
        notesEdit_.setMultiLine(true);
        notesEdit_.setTextToShowWhenEmpty("Notes...", juce::Colours::grey);
        tagsEdit_.setTextToShowWhenEmpty("Tags (comma separated: Warm, Poly...)", juce::Colours::grey);
        addAndMakeVisible(nameEdit_);
        addAndMakeVisible(authorEdit_);
        addAndMakeVisible(notesEdit_);
        addAndMakeVisible(tagsEdit_);

        auto wireBtn = [this](juce::TextButton &b, const juce::String &txt, std::function<void()> fn) {
            b.setButtonText(txt);
            b.onClick = std::move(fn);
            addAndMakeVisible(b);
        };
        auto wireOptBtn = [&](juce::TextButton &b, const juce::String &txt, bool enabled, std::function<void()> fn) {
            wireBtn(b, txt, std::move(fn));
            b.setEnabled(enabled);
        };

        wireBtn(saveMetaBtn_, "Save Meta", [this]() { commitInspectorMeta(); });
        wireBtn(favToggleBtn_, "Star Fav", [this]() { toggleSelectedFavorite(); });
        wireBtn(setDefaultBtn_, "Set Default", [this]() {
            if (selectedPatch_.uri.isNotEmpty())
                manager_.setDefaultPatchUri(selectedPatch_.uri);
        });
        wireBtn(addToPlBtn_, "+To Setlist", [this]() { addSelectedToFirstPlaylist(); });
        wireOptBtn(saveBtn_, "Save", static_cast<bool>(cb_.onSavePatch), [this]() {
            if (cb_.onSavePatch)
                cb_.onSavePatch(nameEdit_.getText().trim(), hasNativeCats_ ? saveCatBox_.getText() : catBox_.getText());
        });
        wireOptBtn(saveAsBtn_, "Save As", static_cast<bool>(cb_.onSavePatchAs), [this]() {
            if (cb_.onSavePatchAs)
                cb_.onSavePatchAs(nameEdit_.getText().trim(), hasNativeCats_ ? saveCatBox_.getText() : catBox_.getText());
        });
        wireOptBtn(revertBtn_, "Revert", static_cast<bool>(cb_.onRevertPatch), [this]() { if (cb_.onRevertPatch) cb_.onRevertPatch(); });
        wireOptBtn(initBtn_, "Init", static_cast<bool>(cb_.onInitPatch), [this]() { if (cb_.onInitPatch) cb_.onInitPatch(); });
        wireOptBtn(mutSubtleBtn_, "Mut 8%", static_cast<bool>(cb_.onMutatePatch), [this]() { if (cb_.onMutatePatch) cb_.onMutatePatch(0.08f); });
        wireOptBtn(mutMedBtn_, "Mut 20%", static_cast<bool>(cb_.onMutatePatch), [this]() { if (cb_.onMutatePatch) cb_.onMutatePatch(0.20f); });
        wireOptBtn(mutFullBtn_, "Rand", static_cast<bool>(cb_.onMutatePatch), [this]() { if (cb_.onMutatePatch) cb_.onMutatePatch(1.00f); });
        wireOptBtn(copyBtn_, "Copy", static_cast<bool>(cb_.onCopyPatch), [this]() { if (cb_.onCopyPatch) cb_.onCopyPatch(); });
        wireOptBtn(pasteBtn_, "Paste", static_cast<bool>(cb_.onPastePatch), [this]() { if (cb_.onPastePatch) cb_.onPastePatch(); });
        wireOptBtn(importBtn_, "Import", static_cast<bool>(cb_.onImportFiles), [this]() { if (cb_.onImportFiles) cb_.onImportFiles(); });
        wireOptBtn(exportSyxBtn_, "Exp .syx", static_cast<bool>(cb_.onExportSyx), [this]() { if (cb_.onExportSyx) cb_.onExportSyx(); });
        wireOptBtn(exportZipBtn_, "Exp .zip", static_cast<bool>(cb_.onExportZip), [this]() { if (cb_.onExportZip) cb_.onExportZip(); });

        reload();
    }

    ~PatchBrowserComponent() override
    {
        sourceChooser_.reset();
        juce::PopupMenu::dismissAllActiveMenus();
    }

    void setTheme(const ToolbarTheme &t)
    {
        theme_ = t;
        const juce::Colour ctaInk = (t.accent.getPerceivedBrightness() > 0.6f) ? juce::Colour(0xff0b0d10) : t.ink;
        importBankBtn_.setColour(juce::TextButton::buttonColourId, t.accent);
        importBankBtn_.setColour(juce::TextButton::buttonOnColourId, t.accent.brighter(0.1f));
        importBankBtn_.setColour(juce::TextButton::textColourOffId, ctaInk);
        importBankBtn_.setColour(juce::TextButton::textColourOnId, ctaInk);
        repaint();
    }

    void setNativeCategories(std::vector<juce::String> cats, int defaultSaveIdx = 0)
    {
        nativeCategories_ = std::move(cats);
        hasNativeCats_ = !nativeCategories_.empty();
        saveCatBox_.clear(juce::dontSendNotification);
        for (size_t i = 0; i < nativeCategories_.size(); ++i)
            saveCatBox_.addItem(nativeCategories_[i], static_cast<int>(i) + 1);
        if (hasNativeCats_) {
            saveCatBox_.setSelectedItemIndex(std::clamp(defaultSaveIdx, 0, static_cast<int>(nativeCategories_.size()) - 1),
                                             juce::dontSendNotification);
        }
        saveCatBox_.setVisible(hasNativeCats_);
        rebuildCategoryCombo();
        resized();
    }

    void setImportBankCtaText(const juce::String &text, const juce::String &tooltip = {})
    {
        showImportCta_ = text.isNotEmpty() && static_cast<bool>(cb_.onImportFiles);
        importBankBtn_.setButtonText(text);
        if (tooltip.isNotEmpty())
            importBankBtn_.setTooltip(tooltip);
        importBankBtn_.setVisible(showImportCta_);
        resized();
    }

    void setCurrentPatchUri(const juce::String &uri, bool dirty)
    {
        currentUri_ = uri;
        currentDirty_ = dirty;
        patchList_.repaint();
    }

    void reload()
    {
        rebuildBankRows();
        refreshTagCombo();
        refreshFilteredList();
    }

    void selectBankById(const juce::String &bankId)
    {
        if (bankId.isEmpty())
            return;
        for (size_t i = 0; i < bankRows_.size(); ++i) {
            if (bankRows_[i].kind == BankNavRow::Kind::Bank && bankRows_[i].id == bankId) {
                bankList_.selectRow(static_cast<int>(i));
                return;
            }
        }
    }

    void setShowInit(bool show)
    {
        showInitBtn_.setToggleState(show, juce::dontSendNotification);
        filter_.hideInit = !show;
        refreshFilteredList();
    }

    void setSort(PatchSort sort)
    {
        sortBox_.setSelectedId(static_cast<int>(sort) + 1, juce::dontSendNotification);
        filter_.sort = sort;
        refreshFilteredList();
    }

    const std::vector<PatchRecord> &filteredPatches() const noexcept { return filtered_; }
    bool autoAuditionEnabled() const noexcept { return auditionBtn_.getToggleState(); }
    juce::String selectedBankId() const { return filter_.bankId; }

    void focusSearchBox()
    {
        searchBox_.grabKeyboardFocus();
    }

    bool keyPressed(const juce::KeyPress &key) override
    {
        if (key == juce::KeyPress::escapeKey) {
            closeBrowser();
            return true;
        }
        if (auto *focused = juce::Component::getCurrentlyFocusedComponent()) {
            if (dynamic_cast<juce::TextEditor *>(focused) != nullptr)
                return false;
        }
        if (key == juce::KeyPress::downKey || key == juce::KeyPress::upKey) {
            const int n = static_cast<int>(filtered_.size());
            if (n <= 0)
                return true;
            const int cur = patchList_.getSelectedRow();
            const int next = std::clamp((cur < 0 ? 0 : cur) + (key == juce::KeyPress::downKey ? 1 : -1), 0, n - 1);
            if (next == cur)
                return true;
            patchList_.selectRow(next);
            selectedPatch_ = filtered_[static_cast<size_t>(next)];
            populateInspector(selectedPatch_);
            if (cb_.onLoadPatch)
                cb_.onLoadPatch(selectedPatch_);
            manager_.recordRecent(selectedPatch_.uri);
            if (auditionBtn_.getToggleState() && cb_.onAutoAudition)
                cb_.onAutoAudition();
            return true;
        }
        if (key == juce::KeyPress::leftKey || key == juce::KeyPress::rightKey) {
            const int n = static_cast<int>(bankRows_.size());
            if (n <= 0)
                return true;
            const int cur = bankList_.getSelectedRow();
            const int next = std::clamp((cur < 0 ? 0 : cur) + (key == juce::KeyPress::rightKey ? 1 : -1), 0, n - 1);
            bankList_.selectRow(next);
            return true;
        }
        if (key == juce::KeyPress::returnKey) {
            const int cur = patchList_.getSelectedRow();
            if (cur >= 0 && cur < static_cast<int>(filtered_.size())) {
                selectedPatch_ = filtered_[static_cast<size_t>(cur)];
                if (cb_.onLoadPatch)
                    cb_.onLoadPatch(selectedPatch_);
                manager_.recordRecent(selectedPatch_.uri);
            }
            closeBrowser();
            return true;
        }
        return false;
    }

    void paint(juce::Graphics &g) override
    {
        const auto b = getLocalBounds().toFloat();
        g.fillAll(theme_.bg);
        g.setColour(theme_.border);
        g.drawRect(b, 1.5f);

        g.setColour(theme_.ink);
        g.setFont(juce::FontOptions(14.0f, juce::Font::bold));
        g.drawText("PATCH & BANK BROWSER", 12, 8, 230, 24, juce::Justification::centredLeft);

        g.setColour(theme_.muted);
        g.setFont(juce::FontOptions(11.0f));
        const juce::String countTxt = juce::String(static_cast<int>(filtered_.size())) + " patches";
        g.drawText(countTxt, 238, 10, 140, 20, juce::Justification::centredLeft);
        if (showImportCta_) {
            g.drawText("Drop .syx banks anywhere", 380, 10, std::max(0, getWidth() - 470), 20,
                       juce::Justification::centredRight, true);
        }
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(10);
        auto header = r.removeFromTop(28);
        closeBtn_.setBounds(header.removeFromRight(68));
        r.removeFromTop(6);

        // Filter bar: scales cleanly down to ~860px wide windows.
        auto filterRow = r.removeFromTop(26);
        const bool compact = filterRow.getWidth() < 920;
        const int fixedControlsW = compact ? (92 + 78 + 78 + 60 + 42 + 52 + 58 + 28)
                                           : (104 + 90 + 86 + 68 + 48 + 58 + 64 + 28);
        const int searchW = std::max(100, filterRow.getWidth() - fixedControlsW);
        searchBox_.setBounds(filterRow.removeFromLeft(searchW));
        filterRow.removeFromLeft(4);
        catBox_.setBounds(filterRow.removeFromLeft(compact ? 92 : 104));
        filterRow.removeFromLeft(4);
        tagBox_.setBounds(filterRow.removeFromLeft(compact ? 78 : 90));
        filterRow.removeFromLeft(4);
        sortBox_.setBounds(filterRow.removeFromLeft(compact ? 78 : 86));
        filterRow.removeFromLeft(4);
        showInitBtn_.setBounds(filterRow.removeFromLeft(compact ? 60 : 68));
        filterRow.removeFromLeft(4);
        favOnlyBtn_.setBounds(filterRow.removeFromLeft(compact ? 42 : 48));
        filterRow.removeFromLeft(4);
        hideDupBtn_.setBounds(filterRow.removeFromLeft(compact ? 52 : 58));
        filterRow.removeFromLeft(4);
        auditionBtn_.setBounds(filterRow);
        r.removeFromTop(8);

        // 3 panes
        const int leftW = std::clamp(r.getWidth() / 4, 196, 250);
        const int rightW = std::clamp(r.getWidth() / 4, 185, 250);
        auto left = r.removeFromLeft(leftW);
        r.removeFromLeft(8);
        auto right = r.removeFromRight(rightW);
        r.removeFromRight(8);
        auto center = r;

        if (showImportCta_) {
            importBankBtn_.setBounds(left.removeFromTop(26));
            left.removeFromTop(4);
        }
        auto leftFoot3 = left.removeFromBottom(22);
        left.removeFromBottom(3);
        auto leftFoot2 = left.removeFromBottom(22);
        left.removeFromBottom(3);
        auto leftFoot1 = left.removeFromBottom(22);
        left.removeFromBottom(4);
        bankList_.setBounds(left);

        const int bw4a = (leftFoot1.getWidth() - 9) / 4;
        bankUpBtn_.setBounds(leftFoot1.removeFromLeft(bw4a));
        leftFoot1.removeFromLeft(3);
        bankDownBtn_.setBounds(leftFoot1.removeFromLeft(bw4a));
        leftFoot1.removeFromLeft(3);
        addBankBtn_.setBounds(leftFoot1.removeFromLeft(bw4a));
        leftFoot1.removeFromLeft(3);
        addPlaylistBtn_.setBounds(leftFoot1);

        const int bw4b = (leftFoot2.getWidth() - 9) / 4;
        renBankBtn_.setBounds(leftFoot2.removeFromLeft(bw4b));
        leftFoot2.removeFromLeft(3);
        dupBankBtn_.setBounds(leftFoot2.removeFromLeft(bw4b));
        leftFoot2.removeFromLeft(3);
        delBankBtn_.setBounds(leftFoot2.removeFromLeft(bw4b));
        leftFoot2.removeFromLeft(3);
        midiBankBtn_.setBounds(leftFoot2);

        const int bw5 = (leftFoot3.getWidth() - 12) / 5;
        addFolderBtn_.setBounds(leftFoot3.removeFromLeft(bw5));
        leftFoot3.removeFromLeft(3);
        addFileBtn_.setBounds(leftFoot3.removeFromLeft(bw5));
        leftFoot3.removeFromLeft(3);
        removeSrcBtn_.setBounds(leftFoot3.removeFromLeft(bw5));
        leftFoot3.removeFromLeft(3);
        rescanBtn_.setBounds(leftFoot3.removeFromLeft(bw5));
        leftFoot3.removeFromLeft(3);
        revealBtn_.setBounds(leftFoot3);

        patchList_.setBounds(center);

        // Right inspector
        auto nameRow = right.removeFromTop(24);
        if (hasNativeCats_) {
            saveCatBox_.setBounds(nameRow.removeFromRight(82));
            nameRow.removeFromRight(4);
        }
        nameEdit_.setBounds(nameRow);
        right.removeFromTop(4);
        authorEdit_.setBounds(right.removeFromTop(22));
        right.removeFromTop(4);
        tagsEdit_.setBounds(right.removeFromTop(22));
        right.removeFromTop(4);
        notesEdit_.setBounds(right.removeFromTop(48));
        right.removeFromTop(6);

        auto row2 = [&](juce::Component &a, juce::Component &b) {
            auto row = right.removeFromTop(24);
            const int half = (row.getWidth() - 4) / 2;
            a.setBounds(row.removeFromLeft(half));
            row.removeFromLeft(4);
            b.setBounds(row);
            right.removeFromTop(4);
        };
        auto row3 = [&](juce::Component &a, juce::Component &b, juce::Component &c) {
            auto row = right.removeFromTop(24);
            const int w3 = (row.getWidth() - 8) / 3;
            a.setBounds(row.removeFromLeft(w3));
            row.removeFromLeft(4);
            b.setBounds(row.removeFromLeft(w3));
            row.removeFromLeft(4);
            c.setBounds(row);
            right.removeFromTop(4);
        };

        row2(saveMetaBtn_, favToggleBtn_);
        row2(setDefaultBtn_, addToPlBtn_);
        row2(saveBtn_, saveAsBtn_);
        row2(revertBtn_, initBtn_);
        row3(mutSubtleBtn_, mutMedBtn_, mutFullBtn_);
        row2(copyBtn_, pasteBtn_);
        row3(importBtn_, exportSyxBtn_, exportZipBtn_);
    }

private:
    struct BankNavRow
    {
        enum class Kind { All, Favorites, Recents, Bank, Cartridge, ExternalSource, Playlist };
        Kind kind = Kind::All;
        juce::String label;
        juce::String id;
        int bankVecIndex = -1;
        juce::File revealPath;
    };

    struct BankListModel final : public juce::ListBoxModel
    {
        PatchBrowserComponent *owner = nullptr;

        int getNumRows() override { return owner ? static_cast<int>(owner->bankRows_.size()) : 0; }

        void paintListBoxItem(int row, juce::Graphics &g, int w, int h, bool selected) override
        {
            if (owner == nullptr || row < 0 || row >= static_cast<int>(owner->bankRows_.size()))
                return;
            const auto &item = owner->bankRows_[static_cast<size_t>(row)];
            g.fillAll(selected ? owner->theme_.accent.withAlpha(0.35f) : owner->theme_.surface);
            g.setColour(item.kind == BankNavRow::Kind::ExternalSource && item.label.startsWith("[OFF]")
                            ? owner->theme_.muted
                            : owner->theme_.ink);
            g.setFont(juce::FontOptions(12.0f, selected ? juce::Font::bold : juce::Font::plain));
            g.drawText(item.label, 8, 0, w - 12, h, juce::Justification::centredLeft, true);
        }

        void selectedRowsChanged(int lastRow) override
        {
            if (owner != nullptr)
                owner->onBankRowSelected(lastRow);
        }

        void listBoxItemClicked(int row, const juce::MouseEvent &e) override
        {
            if (owner != nullptr && e.mods.isPopupMenu())
                owner->showBankRowContextMenu(row);
        }

        void listBoxItemDoubleClicked(int row, const juce::MouseEvent &e) override
        {
            if (e.mods.isPopupMenu() || e.mods.isAltDown())
                return;
            if (owner == nullptr || row < 0 || row >= static_cast<int>(owner->bankRows_.size()))
                return;
            const auto &item = owner->bankRows_[static_cast<size_t>(row)];
            if (item.kind == BankNavRow::Kind::Cartridge && owner->cb_.onLoadCartridge)
                owner->cb_.onLoadCartridge(item.id);
            else if (item.kind == BankNavRow::Kind::ExternalSource || item.kind == BankNavRow::Kind::Bank)
                owner->revealRow(item);
        }
    };

    void rebuildCategoryCombo()
    {
        const auto prev = catBox_.getText();
        catBox_.clear(juce::dontSendNotification);
        int cid = 1;
        for (const auto &cat : standardCategories())
            catBox_.addItem(cat, cid++);
        if (hasNativeCats_) {
            catBox_.addSeparator();
            for (const auto &nc : nativeCategories_)
                catBox_.addItem(nc, cid++);
        }
        bool restored = false;
        for (int i = 0; i < catBox_.getNumItems(); ++i) {
            if (prev.isNotEmpty() && catBox_.getItemText(i).equalsIgnoreCase(prev)) {
                catBox_.setSelectedItemIndex(i, juce::dontSendNotification);
                restored = true;
                break;
            }
        }
        if (!restored)
            catBox_.setSelectedId(1, juce::dontSendNotification);
    }

    void refreshTagCombo()
    {
        const auto prev = tagBox_.getSelectedId() > 1 ? tagBox_.getText() : juce::String{};
        tagBox_.clear(juce::dontSendNotification);
        tagBox_.addItem("All Tags", 1);
        int tid = 2;
        int restoreId = 1;
        for (const auto &tag : manager_.allTags()) {
            if (prev.isNotEmpty() && tag.equalsIgnoreCase(prev))
                restoreId = tid;
            tagBox_.addItem(tag, tid++);
        }
        tagBox_.setSelectedId(restoreId, juce::dontSendNotification);
        if (restoreId == 1)
            filter_.requiredTags.clear();
    }

    void rebuildBankRows()
    {
        bankRows_.clear();
        bankNameCache_.clear();
        bankRows_.push_back({BankNavRow::Kind::All, "All Banks", {}, -1, {}});
        bankRows_.push_back({BankNavRow::Kind::Favorites, "* Favorites", {}, -1, {}});
        bankRows_.push_back({BankNavRow::Kind::Recents, "Recents", {}, -1, {}});

        const auto &banks = manager_.banks();
        for (size_t i = 0; i < banks.size(); ++i) {
            const auto &b = banks[i];
            bankNameCache_[b.id] = b.name;
            const juce::String tag = (b.kind == BankKind::User) ? "[U] "
                                   : (b.kind == BankKind::HardwareRom) ? "[ROM] "
                                   : (b.kind == BankKind::Cartridge) ? "[CART] " : "[F] ";
            const auto mb = manager_.midiBankAssignmentFor(b.id);
            const juce::String ccSuffix = (mb.first >= 0 && mb.second >= 0)
                                              ? (" [CC " + juce::String(mb.first) + "/" + juce::String(mb.second) + "]")
                                              : juce::String{};
            juce::File reveal = b.folderPath;
            if (reveal == juce::File() && !b.patches.empty())
                reveal = b.patches.front().sourceFile;
            bankRows_.push_back({
                BankNavRow::Kind::Bank,
                tag + b.name + " (" + juce::String(static_cast<int>(b.patches.size())) + ")" + ccSuffix,
                b.id,
                static_cast<int>(i),
                reveal
            });
        }
        for (const auto &c : manager_.cartridgeSlots()) {
            const auto f = c.loadedPath.isEmpty() ? juce::File{} : juce::File::createFileWithoutCheckingPath(c.loadedPath);
            const auto fileLabel = c.loadedPath.isEmpty() ? juce::String("(Empty)") : f.getFileName();
            bankRows_.push_back({BankNavRow::Kind::Cartridge, "[SLOT] " + c.label + ": " + fileLabel, c.slotId, -1, f});
        }
        for (const auto &s : manager_.externalSources()) {
            const auto f = juce::File::createFileWithoutCheckingPath(s.path);
            const juce::String prefix = s.enabled ? "[SRC] " : "[OFF] ";
            bankRows_.push_back({BankNavRow::Kind::ExternalSource, prefix + f.getFileName(), s.id, -1, f});
        }
        for (const auto &pl : manager_.playlists()) {
            bankRows_.push_back({
                BankNavRow::Kind::Playlist,
                "[LIST] " + pl.name + " (" + juce::String(static_cast<int>(pl.entries.size())) + ")",
                pl.id,
                -1,
                {}
            });
        }
        if (filter_.bankId.isNotEmpty()
            && std::none_of(banks.begin(), banks.end(), [this](const BankRecord &b) { return b.id == filter_.bankId; })) {
            filter_.bankId.clear();
        }
        const auto &playlists = manager_.playlists();
        if (filter_.playlistId.isNotEmpty()
            && std::none_of(playlists.begin(), playlists.end(),
                            [this](const Playlist &pl) { return pl.id == filter_.playlistId; })) {
            filter_.playlistId.clear();
        }
        bankList_.updateContent();
        updateBankCrudButtons();
    }

    void closeBrowser()
    {
        if (cb_.onStopAudition)
            cb_.onStopAudition();
        setVisible(false);
        if (cb_.onClose)
            cb_.onClose();
    }

    const BankRecord *selectedUserBank() const noexcept
    {
        const int row = bankList_.getSelectedRow();
        if (row < 0 || row >= static_cast<int>(bankRows_.size()))
            return nullptr;
        const auto &item = bankRows_[static_cast<size_t>(row)];
        if (item.kind != BankNavRow::Kind::Bank || item.bankVecIndex < 0)
            return nullptr;
        const auto &banks = manager_.banks();
        if (item.bankVecIndex >= static_cast<int>(banks.size()))
            return nullptr;
        const auto &bank = banks[static_cast<size_t>(item.bankVecIndex)];
        if (bank.kind != BankKind::User || bank.readOnly)
            return nullptr;
        return &bank;
    }

    const BankNavRow *selectedNavRow() const noexcept
    {
        const int row = bankList_.getSelectedRow();
        if (row < 0 || row >= static_cast<int>(bankRows_.size()))
            return nullptr;
        return &bankRows_[static_cast<size_t>(row)];
    }

    void updateBankCrudButtons()
    {
        const bool userBank = (selectedUserBank() != nullptr);
        addBankBtn_.setEnabled(static_cast<bool>(cb_.onCreateUserBank));
        renBankBtn_.setEnabled(userBank && static_cast<bool>(cb_.onRenameUserBank));
        dupBankBtn_.setEnabled(userBank && static_cast<bool>(cb_.onDuplicateUserBank));
        delBankBtn_.setEnabled(userBank && static_cast<bool>(cb_.onDeleteUserBank));

        const auto *sel = selectedNavRow();
        const int bankIdx = (sel != nullptr) ? sel->bankVecIndex : -1;
        const int numBanks = static_cast<int>(manager_.banks().size());
        bankUpBtn_.setEnabled(bankIdx > 0 && bankIdx < numBanks);
        bankDownBtn_.setEnabled(bankIdx >= 0 && bankIdx + 1 < numBanks);
        midiBankBtn_.setEnabled(sel != nullptr && sel->kind == BankNavRow::Kind::Bank);
        removeSrcBtn_.setEnabled(sel != nullptr && sel->kind == BankNavRow::Kind::ExternalSource);
        revealBtn_.setEnabled(sel != nullptr && sel->revealPath != juce::File());
    }

    void onBankRowSelected(int row)
    {
        updateBankCrudButtons();
        if (row < 0 || row >= static_cast<int>(bankRows_.size()))
            return;
        const auto &item = bankRows_[static_cast<size_t>(row)];
        if (item.kind == BankNavRow::Kind::ExternalSource || item.kind == BankNavRow::Kind::Cartridge)
            return;
        filter_.bankId.clear();
        filter_.playlistId.clear();
        filter_.recentsOnly = false;
        if (item.kind == BankNavRow::Kind::Favorites) {
            if (!filter_.favoritesOnly)
                favoritesViaNav_ = true;
            filter_.favoritesOnly = true;
            favOnlyBtn_.setToggleState(true, juce::dontSendNotification);
            refreshFilteredList();
            return;
        }
        if (favoritesViaNav_) {
            favoritesViaNav_ = false;
            filter_.favoritesOnly = false;
            favOnlyBtn_.setToggleState(false, juce::dontSendNotification);
        }
        if (item.kind == BankNavRow::Kind::Recents)
            filter_.recentsOnly = true;
        if (item.kind == BankNavRow::Kind::Bank)
            filter_.bankId = item.id;
        if (item.kind == BankNavRow::Kind::Playlist)
            filter_.playlistId = item.id;
        refreshFilteredList();
    }

    void showBankRowContextMenu(int row)
    {
        if (row < 0 || row >= static_cast<int>(bankRows_.size()))
            return;
        bankList_.selectRow(row);
        const auto item = bankRows_[static_cast<size_t>(row)];
        juce::PopupMenu menu;
        if (item.revealPath != juce::File())
            menu.addItem(1, "Reveal in Explorer / Finder");
        if (item.kind == BankNavRow::Kind::ExternalSource) {
            const bool isOff = item.label.startsWith("[OFF]");
            menu.addItem(2, isOff ? "Include Source" : "Exclude Source (keep files)");
            menu.addItem(3, "Remove Source (keep files)");
        } else if (item.kind == BankNavRow::Kind::Bank) {
            menu.addItem(4, "Assign MIDI Bank (CC0 / CC32)...");
            if (manager_.midiBankAssignmentFor(item.id).first >= 0)
                menu.addItem(5, "Clear MIDI Bank Assignment");
            if (selectedUserBank() != nullptr) {
                menu.addSeparator();
                if (cb_.onRenameUserBank) menu.addItem(6, "Rename Bank...");
                if (cb_.onDuplicateUserBank) menu.addItem(7, "Duplicate Bank");
                if (cb_.onDeleteUserBank) menu.addItem(8, "Delete Bank");
            }
        }
        if (menu.getNumItems() == 0)
            return;
        auto opts = juce::PopupMenu::Options().withTargetComponent(&bankList_);
        const auto rowRect = bankList_.getRowPosition(row, true);
        if (!rowRect.isEmpty())
            opts = opts.withTargetScreenArea(bankList_.localAreaToGlobal(rowRect));
        menu.showMenuAsync(opts,
                           [safe = juce::Component::SafePointer<PatchBrowserComponent>(this), item](int res) {
                               if (safe == nullptr || res == 0)
                                   return;
                               if (res == 1) safe->revealRow(item);
                               else if (res == 2) {
                                   const bool isOff = item.label.startsWith("[OFF]");
                                   safe->manager_.setExternalSourceEnabled(item.id, isOff);
                                   if (safe->cb_.onRescan) safe->cb_.onRescan();
                                   safe->reload();
                               } else if (res == 3) safe->removeSelectedExternalSource();
                               else if (res == 4) safe->promptMidiBankAssignment();
                               else if (res == 5) {
                                   safe->manager_.clearMidiBankAssignment(item.id);
                                   if (safe->cb_.onMidiBankChanged) safe->cb_.onMidiBankChanged(item.id, -1, -1);
                                   safe->rebuildBankRows();
                               } else if (res == 6) safe->promptRenameBank();
                               else if (res == 7) safe->duplicateSelectedBank();
                               else if (res == 8) safe->deleteSelectedBank();
                           });
    }

    void revealRow(const BankNavRow &item)
    {
        if (item.revealPath == juce::File())
            return;
        if (cb_.onRevealPath)
            cb_.onRevealPath(item.revealPath);
        else
            item.revealPath.revealToUser();
    }

    void revealSelectedRow()
    {
        if (const auto *sel = selectedNavRow())
            revealRow(*sel);
    }

    void reorderSelectedBank(int delta)
    {
        const int row = bankList_.getSelectedRow();
        if (row < 0 || row >= static_cast<int>(bankRows_.size()))
            return;
        const int idx = bankRows_[static_cast<size_t>(row)].bankVecIndex;
        if (idx < 0)
            return;
        if (manager_.moveBank(idx, idx + delta)) {
            rebuildBankRows();
            bankList_.selectRow(row + delta);
        }
    }

    void refreshFilteredList()
    {
        filtered_ = manager_.query(filter_);
        patchList_.updateContent();
        patchList_.repaint();
        repaint();
    }

    // Patch ListBoxModel
    int getNumRows() override { return static_cast<int>(filtered_.size()); }

    void paintListBoxItem(int row, juce::Graphics &g, int w, int h, bool selected) override
    {
        if (row < 0 || row >= static_cast<int>(filtered_.size()))
            return;
        const auto &p = filtered_[static_cast<size_t>(row)];
        const bool isCurrent = (p.uri == currentUri_);
        const auto meta = manager_.metadataFor(p.uri);
        const bool isFav = meta.favorite;
        const bool showBankCol = filter_.bankId.isEmpty() || filter_.recentsOnly || filter_.playlistId.isNotEmpty();

        g.fillAll(selected ? theme_.accent.withAlpha(0.35f)
                           : (row % 2 == 0 ? theme_.surface : theme_.bg));
        g.setColour(isFav ? theme_.warn : theme_.muted);
        g.setFont(juce::FontOptions(13.0f, juce::Font::bold));
        g.drawText(isFav ? "*" : ".", 6, 0, 18, h, juce::Justification::centred);

        const int catW = 82;
        const int bankW = (showBankCol && w > 340) ? 110 : 0;
        const int nameW = std::max(60, w - 32 - catW - bankW - (bankW > 0 ? 6 : 0));

        g.setColour(theme_.ink);
        g.setFont(juce::FontOptions(12.0f, isCurrent ? juce::Font::bold : juce::Font::plain));
        const juce::String disp = (isCurrent && currentDirty_ ? "* " : "") + p.name;
        g.drawText(disp, 26, 0, nameW, h, juce::Justification::centredLeft, true);

        if (bankW > 0) {
            const auto it = bankNameCache_.find(p.bankId);
            const auto bName = (it != bankNameCache_.end()) ? it->second : p.bankId;
            g.setColour(theme_.muted.withAlpha(0.85f));
            g.setFont(juce::FontOptions(10.0f));
            g.drawText(bName, 26 + nameW + 4, 0, bankW, h, juce::Justification::centredRight, true);
        }

        const juce::String cat = meta.customCategory.isNotEmpty() ? meta.customCategory
                               : (p.nativeCategory.isNotEmpty() ? p.nativeCategory : p.stdCategory);
        g.setColour(theme_.muted);
        g.setFont(juce::FontOptions(10.5f));
        g.drawText(cat, w - catW - 6, 0, catW, h, juce::Justification::centredRight, true);
    }

    void listBoxItemClicked(int row, const juce::MouseEvent &e) override
    {
        if (e.mods.isPopupMenu() || e.mods.isAltDown())
            return;
        if (row < 0 || row >= static_cast<int>(filtered_.size()))
            return;
        selectedPatch_ = filtered_[static_cast<size_t>(row)];
        populateInspector(selectedPatch_);

        if (e.x < 24) {
            manager_.toggleFavorite(selectedPatch_.uri);
            refreshFilteredList();
            return;
        }
        if (cb_.onLoadPatch)
            cb_.onLoadPatch(selectedPatch_);
        manager_.recordRecent(selectedPatch_.uri);
        if (auditionBtn_.getToggleState() && cb_.onAutoAudition)
            cb_.onAutoAudition();
    }

    void listBoxItemDoubleClicked(int row, const juce::MouseEvent &e) override
    {
        if (e.mods.isPopupMenu() || e.mods.isAltDown())
            return;
        if (row < 0 || row >= static_cast<int>(filtered_.size()))
            return;
        selectedPatch_ = filtered_[static_cast<size_t>(row)];
        if (cb_.onLoadPatch)
            cb_.onLoadPatch(selectedPatch_);
        manager_.recordRecent(selectedPatch_.uri);
        closeBrowser();
    }

    void populateInspector(const PatchRecord &p)
    {
        const auto meta = manager_.metadataFor(p.uri);
        nameEdit_.setText(p.name, false);
        if (hasNativeCats_) {
            int matchedCat = 0;
            for (int i = 0; i < saveCatBox_.getNumItems(); ++i) {
                if (saveCatBox_.getItemText(i).equalsIgnoreCase(p.nativeCategory)) {
                    matchedCat = i;
                    break;
                }
            }
            saveCatBox_.setSelectedItemIndex(matchedCat, juce::dontSendNotification);
        }
        authorEdit_.setText(meta.author, false);
        notesEdit_.setText(meta.notes, false);
        tagsEdit_.setText(meta.tags.joinIntoString(", "), false);
    }

    void commitInspectorMeta()
    {
        if (selectedPatch_.uri.isEmpty())
            return;
        auto meta = manager_.metadataFor(selectedPatch_.uri);
        meta.author = authorEdit_.getText().trim();
        meta.notes = notesEdit_.getText().trim();
        meta.tags = juce::StringArray::fromTokens(tagsEdit_.getText(), ",", "");
        meta.tags.trim();
        meta.tags.removeEmptyStrings();
        manager_.setMetadata(selectedPatch_.uri, meta);
        refreshTagCombo();
        refreshFilteredList();
    }

    void toggleSelectedFavorite()
    {
        if (selectedPatch_.uri.isEmpty())
            return;
        manager_.toggleFavorite(selectedPatch_.uri);
        refreshFilteredList();
    }

    void addSelectedToFirstPlaylist()
    {
        if (selectedPatch_.uri.isEmpty())
            return;
        const juce::String plId = manager_.playlists().empty()
                                      ? manager_.createPlaylist("Stage Setlist 1")
                                      : manager_.playlists().front().id;
        manager_.addToPlaylist(plId, selectedPatch_.uri, -1);
        rebuildBankRows();
    }

    void promptAddExternalFolder()
    {
        sourceChooser_ = std::make_unique<juce::FileChooser>(
            "Connect Patch Library Folder (non-destructive)",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory));
        sourceChooser_->launchAsync(
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
            [safe = juce::Component::SafePointer<PatchBrowserComponent>(this)](const juce::FileChooser &fc) {
                if (safe == nullptr)
                    return;
                const auto dir = fc.getResult();
                if (!dir.isDirectory())
                    return;
                if (safe->cb_.onAddExternalFolder)
                    safe->cb_.onAddExternalFolder(dir);
                else
                    safe->manager_.addExternalSource(dir);
                if (safe->cb_.onRescan)
                    safe->cb_.onRescan();
                safe->reload();
            });
    }

    void promptAddExternalFile()
    {
        sourceChooser_ = std::make_unique<juce::FileChooser>(
            "Connect Patch Bank File or .zip Archive (non-destructive)",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
            "*.syx;*.mid;*.midi;*.zip;*.prm;*.PRM;*.fxp;*.fxb;*.an1;*.an1xpatch;*.nl3patch;*.pulsepatch;*.atc1;*.oamtx;*.xml");
        sourceChooser_->launchAsync(
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe = juce::Component::SafePointer<PatchBrowserComponent>(this)](const juce::FileChooser &fc) {
                if (safe == nullptr)
                    return;
                const auto file = fc.getResult();
                if (!file.existsAsFile())
                    return;
                if (safe->cb_.onAddExternalFile)
                    safe->cb_.onAddExternalFile(file);
                else
                    safe->manager_.addExternalSource(file);
                if (safe->cb_.onRescan)
                    safe->cb_.onRescan();
                safe->reload();
            });
    }

    void removeSelectedExternalSource()
    {
        const auto *sel = selectedNavRow();
        if (sel == nullptr || sel->kind != BankNavRow::Kind::ExternalSource)
            return;
        const auto srcId = sel->id;
        if (cb_.onRemoveExternalSource)
            cb_.onRemoveExternalSource(srcId);
        else
            manager_.removeExternalSource(srcId);
        if (cb_.onRescan)
            cb_.onRescan();
        reload();
    }

    void promptMidiBankAssignment()
    {
        const auto *sel = selectedNavRow();
        if (sel == nullptr || sel->kind != BankNavRow::Kind::Bank)
            return;
        const auto bankId = sel->id;
        const auto cur = manager_.midiBankAssignmentFor(bankId);
        auto *aw = new juce::AlertWindow("MIDI Bank Select Assignment",
                                         "Map CC0 (MSB) / CC32 (LSB) to this bank. Leave MSB blank to clear.",
                                         juce::MessageBoxIconType::NoIcon, this);
        aw->addTextEditor("msb", cur.first >= 0 ? juce::String(cur.first) : juce::String{}, "MSB (CC0, 0-127):");
        aw->addTextEditor("lsb", cur.second >= 0 ? juce::String(cur.second) : "0", "LSB (CC32, 0-127):");
        aw->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
        aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        aw->enterModalState(true, juce::ModalCallbackFunction::create([bankId,
            safeAw = juce::Component::SafePointer<juce::AlertWindow>(aw),
            safe = juce::Component::SafePointer<PatchBrowserComponent>(this)](int res) {
            if (res != 1 || safe == nullptr || safeAw == nullptr)
                return;
            const auto msbTxt = safeAw->getTextEditorContents("msb").trim();
            if (msbTxt.isEmpty()) {
                safe->manager_.clearMidiBankAssignment(bankId);
                if (safe->cb_.onMidiBankChanged) safe->cb_.onMidiBankChanged(bankId, -1, -1);
            } else {
                const int msb = msbTxt.getIntValue();
                const int lsb = safeAw->getTextEditorContents("lsb").trim().getIntValue();
                if (safe->manager_.assignMidiBank(msb, lsb, bankId) && safe->cb_.onMidiBankChanged)
                    safe->cb_.onMidiBankChanged(bankId, msb, lsb);
            }
            safe->rebuildBankRows();
        }), true);
    }

    void promptNewBank()
    {
        if (!cb_.onCreateUserBank)
            return;
        auto *aw = new juce::AlertWindow("New User Bank", "Enter folder name for the new user bank:",
                                         juce::MessageBoxIconType::NoIcon, this);
        aw->addTextEditor("name", "My Bank", "Bank Name:");
        aw->addButton("Create", 1, juce::KeyPress(juce::KeyPress::returnKey));
        aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        aw->enterModalState(true, juce::ModalCallbackFunction::create([
            safeAw = juce::Component::SafePointer<juce::AlertWindow>(aw),
            safe = juce::Component::SafePointer<PatchBrowserComponent>(this)](int res) {
            if (res != 1 || safe == nullptr || safeAw == nullptr || !safe->cb_.onCreateUserBank)
                return;
            const auto name = safeAw->getTextEditorContents("name").trim();
            if (name.isEmpty())
                return;
            safe->cb_.onCreateUserBank(name);
            safe->reload();
        }), true);
    }

    void promptRenameBank()
    {
        if (!cb_.onRenameUserBank)
            return;
        const auto *bank = selectedUserBank();
        if (bank == nullptr)
            return;
        const auto bankId = bank->id;
        auto *aw = new juce::AlertWindow("Rename User Bank", "Enter new name for user bank:",
                                         juce::MessageBoxIconType::NoIcon, this);
        aw->addTextEditor("name", bank->name, "Name:");
        aw->addButton("Rename", 1, juce::KeyPress(juce::KeyPress::returnKey));
        aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        aw->enterModalState(true, juce::ModalCallbackFunction::create([bankId,
            safeAw = juce::Component::SafePointer<juce::AlertWindow>(aw),
            safe = juce::Component::SafePointer<PatchBrowserComponent>(this)](int res) {
            if (res != 1 || safe == nullptr || safeAw == nullptr || !safe->cb_.onRenameUserBank)
                return;
            const auto name = safeAw->getTextEditorContents("name").trim();
            if (name.isEmpty())
                return;
            safe->cb_.onRenameUserBank(bankId, name);
            safe->reload();
        }), true);
    }

    void duplicateSelectedBank()
    {
        if (!cb_.onDuplicateUserBank)
            return;
        const auto *bank = selectedUserBank();
        if (bank == nullptr)
            return;
        cb_.onDuplicateUserBank(bank->id);
        reload();
    }

    void deleteSelectedBank()
    {
        if (!cb_.onDeleteUserBank)
            return;
        const auto *bank = selectedUserBank();
        if (bank == nullptr)
            return;
        const auto bankId = bank->id;
        cb_.onDeleteUserBank(bankId);
        if (filter_.bankId == bankId)
            filter_.bankId.clear();
        reload();
    }

    void promptNewPlaylist()
    {
        auto *aw = new juce::AlertWindow("New Stage Setlist / Playlist", "Enter playlist name:",
                                         juce::MessageBoxIconType::NoIcon, this);
        aw->addTextEditor("name", "Live Set 1", "Name:");
        aw->addButton("Create", 1, juce::KeyPress(juce::KeyPress::returnKey));
        aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        aw->enterModalState(true, juce::ModalCallbackFunction::create([
            safeAw = juce::Component::SafePointer<juce::AlertWindow>(aw),
            safe = juce::Component::SafePointer<PatchBrowserComponent>(this)](int res) {
            if (res != 1 || safe == nullptr || safeAw == nullptr)
                return;
            const auto name = safeAw->getTextEditorContents("name").trim();
            if (name.isEmpty())
                return;
            safe->manager_.createPlaylist(name);
            safe->rebuildBankRows();
        }), true);
    }

    PatchBankManager &manager_;
    Callbacks cb_;
    ToolbarTheme theme_;
    PatchQueryFilter filter_;
    std::vector<juce::String> nativeCategories_;
    bool hasNativeCats_ = false;
    bool showImportCta_ = false;
    std::vector<BankNavRow> bankRows_;
    std::map<juce::String, juce::String> bankNameCache_;
    std::vector<PatchRecord> filtered_;
    PatchRecord selectedPatch_;
    juce::String currentUri_;
    bool currentDirty_ = false;
    bool favoritesViaNav_ = false;
    std::unique_ptr<juce::FileChooser> sourceChooser_;

    BankListModel bankModel_;
    juce::ListBox bankList_{"Banks"}, patchList_{"Patches"};
    NoMenuClick<juce::TextButton> closeBtn_, showInitBtn_, favOnlyBtn_, hideDupBtn_, auditionBtn_;
    NoMenuClick<juce::TextButton> importBankBtn_;
    NoMenuClick<juce::TextButton> bankUpBtn_, bankDownBtn_, addBankBtn_, addPlaylistBtn_;
    NoMenuClick<juce::TextButton> renBankBtn_, dupBankBtn_, delBankBtn_, midiBankBtn_;
    NoMenuClick<juce::TextButton> addFolderBtn_, addFileBtn_, removeSrcBtn_, rescanBtn_, revealBtn_;
    juce::TextEditor searchBox_, nameEdit_, authorEdit_, notesEdit_, tagsEdit_;
    juce::ComboBox catBox_, tagBox_, sortBox_, saveCatBox_;
    NoMenuClick<juce::TextButton> saveMetaBtn_, favToggleBtn_, setDefaultBtn_, addToPlBtn_;
    NoMenuClick<juce::TextButton> saveBtn_, saveAsBtn_, revertBtn_, initBtn_;
    NoMenuClick<juce::TextButton> mutSubtleBtn_, mutMedBtn_, mutFullBtn_;
    NoMenuClick<juce::TextButton> copyBtn_, pasteBtn_, importBtn_, exportSyxBtn_, exportZipBtn_;
};

} // namespace suite
