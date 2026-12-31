// Copyright (c) 2026
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
//   * Redistributions of source code must retain the above copyright notice,
//     this list of conditions and the following disclaimer.
//   * Redistributions in binary form must reproduce the above copyright notice,
//     this list of conditions and the following disclaimer in the documentation
//     and/or other materials provided with the distribution.
//   * Neither the name of the Aegisub Group nor the names of its contributors
//     may be used to endorse or promote products derived from this software
//     without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
// LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
// CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
// SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
// ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
//
// Aegisub Project http://www.aegisub.org/

#pragma once

#include <libaegisub/fs_fwd.h>
#include <libaegisub/signal.h>

#include <boost/filesystem/path.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

class AssDialogue;
class AssFile;
namespace agi { struct Context; class OptionValue; }

/// A second subtitle file loaded alongside the main one for bilingual
/// comparison or diffing between versions. Alignment between the main lines
/// and the secondary lines is computed from timing with fuzzy tolerance.
class SecondarySubs {
public:
	struct MatchInfo {
		/// Secondary line matched to the main line, or nullptr.
		AssDialogue *line = nullptr;
		/// Match quality, higher is better. 0 when unmatched.
		int score = 0;
		/// Absolute start time difference in milliseconds.
		int start_diff_ms = 0;
		/// Absolute end time difference in milliseconds.
		int end_diff_ms = 0;
	};

	/// One row of the combined alignment view. Either side may be nullptr to
	/// leave a blank row on that side so unmatched lines stay visible.
	struct AlignedRow {
		AssDialogue *main_line = nullptr;
		AssDialogue *secondary_line = nullptr;
	};

private:
	struct EditOp {
		enum Kind { Text, DeleteLine } kind = Text;
		AssDialogue *line = nullptr;
		std::string before;
		std::string after;
		int line_index = -1;
		std::shared_ptr<AssDialogue> saved_line;
	};

	agi::Context *context;
	std::unique_ptr<AssFile> file;
	agi::fs::path filename;
	bool loaded = false;
	bool modified = false;
	unsigned long long generation = 0;

	/// For each main dialogue row, the matched secondary line.
	std::vector<MatchInfo> matches;
	/// Ordered rows of the combined main/secondary alignment, including gap
	/// rows for unmatched lines on either side.
	std::vector<AlignedRow> alignment;
	/// Secondary-only line selected in the grid, if any.
	AssDialogue *focused_extra = nullptr;

	std::vector<EditOp> undo_stack;
	std::vector<EditOp> redo_stack;
	std::size_t saved_undo_depth = 0;
	AssDialogue *coalesce_line = nullptr;

	std::vector<agi::signal::Connection> connections;
	agi::signal::Signal<> AnnounceRowsChanged;
	agi::signal::Signal<> AnnounceChange;

	void OnMainCommit(int type);
	void OnToleranceChanged(agi::OptionValue const& opt);
	void RebuildAlignment();
	void RenumberLines();
	void UpdateModified() { modified = undo_stack.size() != saved_undo_depth; }
	void NotifyRowsChanged() {
		AnnounceRowsChanged();
		AnnounceChange();
	}

public:
	explicit SecondarySubs(agi::Context *context);
	~SecondarySubs();

	/// Load and align a secondary subtitle file. May throw agi::Exception.
	void Load(agi::fs::path const& path, std::string encoding = "");
	/// Unload the secondary subtitle file.
	void Close();
	/// Write the secondary subtitle back to its file. May throw agi::Exception.
	void Save();

	bool IsLoaded() const { return loaded; }
	bool IsModified() const { return modified; }
	agi::fs::path const& Filename() const { return filename; }
	/// Incremented whenever a different secondary file is loaded or unloaded.
	unsigned long long Generation() const { return generation; }

	/// Ordered main/secondary rows including blank cells for unmatched lines.
	std::vector<AlignedRow> const& Alignment() const { return alignment; }

	/// Get the secondary line matched to a main line, or nullptr.
	AssDialogue *MatchedForLine(AssDialogue const *main_line) const;
	/// Get the secondary line matched to a main row, or nullptr.
	AssDialogue *MatchedForRow(int main_row) const;
	/// Get detailed match information for a main line, or nullptr.
	MatchInfo const *MatchInfoForLine(AssDialogue const *main_line) const;
	/// Get detailed match information for a main row, or nullptr.
	MatchInfo const *MatchInfoForRow(int main_row) const;

	/// Select a secondary-only line in the grid for editing.
	void SetFocusedExtra(AssDialogue *line);
	AssDialogue *FocusedExtra() const { return focused_extra; }

	/// Replace the text of a secondary line and mark the file modified.
	void SetLineText(AssDialogue *line, std::string const& text);
	/// Delete a secondary line. The deletion is undoable.
	void DeleteLine(AssDialogue *line);
	/// Start a new undo step on the next text edit.
	void BreakEditCoalescing() { coalesce_line = nullptr; }

	bool CanUndo() const { return !undo_stack.empty(); }
	bool CanRedo() const { return !redo_stack.empty(); }
	void Undo();
	void Redo();

	DEFINE_SIGNAL_ADDERS(AnnounceRowsChanged, AddRowsChangedListener)
	DEFINE_SIGNAL_ADDERS(AnnounceChange, AddChangeListener)
};

/// If the loaded secondary subtitle has unsaved edits, ask the user whether to
/// save them. Returns false if the user cancels the pending close or the save
/// fails.
bool ConfirmSaveSecondarySubs(agi::Context *context);
