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

#include "secondary_subs.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "charset_detect.h"
#include "compat.h"
#include "include/aegisub/context.h"
#include "options.h"
#include "project.h"
#include "subtitle_format.h"

#include <libaegisub/exception.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iterator>

#include <wx/intl.h>
#include <wx/msgdlg.h>

namespace {
/// Score a candidate pair of lines. Returns 0 when the pair is too far apart
/// to be considered a match. The tolerance is the time difference, in
/// milliseconds, accepted directly for either endpoint.
int ScorePair(int main_start, int main_end, int sec_start, int sec_end, int tolerance,
	int& start_diff, int& end_diff)
{
	const int ds = std::abs(main_start - sec_start);
	const int de = std::abs(main_end - sec_end);
	start_diff = ds;
	end_diff = de;

	if (main_end <= main_start || sec_end <= sec_start)
		return 0;

	const int overlap = std::min(main_end, sec_end) - std::max(main_start, sec_start);
	if (overlap <= 0)
		return 0;

	const int main_dur = main_end - main_start;
	const int sec_dur = sec_end - sec_start;
	const double overlap_ratio = std::min(1.0, double(overlap) / std::min(main_dur, sec_dur));
	const int loose = std::max(tolerance * 3, 1000);
	if (ds > loose || de > loose)
		return 0;

	const bool start_close = ds <= tolerance;
	const bool end_close = de <= tolerance;
	const bool valid =
		(start_close && end_close) ||
		(start_close && overlap_ratio >= 0.5) ||
		(end_close && overlap_ratio >= 0.5) ||
		(overlap_ratio >= 0.75 && ds <= loose && de <= loose);
	if (!valid)
		return 0;

	const double scale = std::max(1, tolerance);
	const double start_sim = 1.0 / (1.0 + ds / scale);
	const double end_sim = 1.0 / (1.0 + de / scale);
	const double dur_sim = 1.0 - std::min(1.0, double(std::abs(main_dur - sec_dur)) / std::max(main_dur, sec_dur));

	return 1000 + int(std::lround(400.0 * start_sim + 300.0 * end_sim + 200.0 * overlap_ratio + 100.0 * dur_sim));
}
}

SecondarySubs::SecondarySubs(agi::Context *context)
: context(context)
, file(new AssFile)
{
	connections.push_back(context->ass->AddCommitListener(&SecondarySubs::OnMainCommit, this));
	connections.push_back(OPT_SUB("Subtitle/Secondary/Match Tolerance", &SecondarySubs::OnToleranceChanged, this));
}

SecondarySubs::~SecondarySubs() = default;

bool ConfirmSaveSecondarySubs(agi::Context *context) {
	if (!context || !context->secondarySubs)
		return true;

	SecondarySubs *subs = context->secondarySubs.get();
	if (!subs->IsLoaded() || !subs->IsModified())
		return true;

	int result = wxMessageBox(_("The secondary subtitle has unsaved changes. Save them before closing?"), _("Unsaved changes"), wxYES_NO | wxCANCEL | wxICON_QUESTION, context->parent);
	if (result == wxCANCEL)
		return false;
	if (result == wxNO)
		return true;

	try {
		subs->Save();
		return true;
	}
	catch (agi::Exception const& e) {
		wxMessageBox(to_wx(e.GetMessage()), _("Error saving secondary subtitles"), wxOK | wxICON_ERROR | wxCENTER, context->parent);
		return false;
	}
	catch (std::exception const& e) {
		wxMessageBox(to_wx(std::string(e.what())), _("Error saving secondary subtitles"), wxOK | wxICON_ERROR | wxCENTER, context->parent);
		return false;
	}
	catch (...) {
		wxMessageBox(_("Unknown error"), _("Error saving secondary subtitles"), wxOK | wxICON_ERROR | wxCENTER, context->parent);
		return false;
	}
}

void SecondarySubs::Load(agi::fs::path const& path, std::string encoding) {
	if (encoding.empty())
		encoding = CharSetDetect::GetEncoding(path);

	AssFile temp;
	const SubtitleFormat *reader = SubtitleFormat::GetReader(path, encoding);
	if (!reader)
		throw agi::InvalidInputException("Unknown subtitle format.");
	reader->ReadFile(&temp, path, context->project->Timecodes(), encoding);

	int row = 0;
	for (auto& line : temp.Events)
		line.Row = row++;
	temp.Filename = path;

	focused_extra = nullptr;
	undo_stack.clear();
	redo_stack.clear();
	saved_undo_depth = 0;
	coalesce_line = nullptr;

	file->swap(temp);
	filename = path;
	loaded = true;
	modified = false;
	++generation;

	RebuildAlignment();
	NotifyRowsChanged();
}

void SecondarySubs::Close() {
	if (!loaded)
		return;

	focused_extra = nullptr;
	undo_stack.clear();
	redo_stack.clear();
	saved_undo_depth = 0;
	coalesce_line = nullptr;

	AssFile blank;
	file->swap(blank);
	filename.clear();
	loaded = false;
	modified = false;
	matches.clear();
	alignment.clear();
	++generation;

	NotifyRowsChanged();
}

void SecondarySubs::Save() {
	if (!loaded)
		return;

	const SubtitleFormat *writer = SubtitleFormat::GetWriter(filename);
	if (!writer)
		throw agi::InvalidInputException("Unknown subtitle format.");

	writer->WriteFile(file.get(), filename, context->project->Timecodes(), "");
	saved_undo_depth = undo_stack.size();
	coalesce_line = nullptr;
	modified = false;
	AnnounceChange();
}

AssDialogue *SecondarySubs::MatchedForLine(AssDialogue const *main_line) const {
	if (!main_line)
		return nullptr;
	return MatchedForRow(main_line->Row);
}

AssDialogue *SecondarySubs::MatchedForRow(int main_row) const {
	MatchInfo const *info = MatchInfoForRow(main_row);
	return info ? info->line : nullptr;
}

SecondarySubs::MatchInfo const *SecondarySubs::MatchInfoForLine(AssDialogue const *main_line) const {
	if (!main_line)
		return nullptr;
	return MatchInfoForRow(main_line->Row);
}

SecondarySubs::MatchInfo const *SecondarySubs::MatchInfoForRow(int main_row) const {
	if (main_row < 0 || static_cast<size_t>(main_row) >= matches.size())
		return nullptr;
	MatchInfo const& info = matches[static_cast<size_t>(main_row)];
	return info.line ? &info : nullptr;
}

void SecondarySubs::SetFocusedExtra(AssDialogue *line) {
	if (!loaded)
		line = nullptr;
	if (focused_extra == line)
		return;
	focused_extra = line;
	AnnounceChange();
}

void SecondarySubs::SetLineText(AssDialogue *line, std::string const& text) {
	if (!loaded || !line)
		return;
	const std::string old_text = line->Text.get();
	if (old_text == text)
		return;

	line->Text = boost::flyweight<std::string>(text);

	if (coalesce_line == line && !undo_stack.empty() && undo_stack.back().kind == EditOp::Text) {
		undo_stack.back().after = text;
		if (undo_stack.back().after == undo_stack.back().before) {
			undo_stack.pop_back();
			coalesce_line = nullptr;
		}
	}
	else {
		EditOp op;
		op.kind = EditOp::Text;
		op.line = line;
		op.before = old_text;
		op.after = text;
		undo_stack.push_back(std::move(op));
		coalesce_line = line;
	}

	redo_stack.clear();
	UpdateModified();
	AnnounceChange();
}

void SecondarySubs::RenumberLines() {
	int row = 0;
	for (auto& line : file->Events)
		line.Row = row++;
}

void SecondarySubs::DeleteLine(AssDialogue *line) {
	if (!loaded || !line)
		return;
	auto it = file->iterator_to(*line);
	if (it == file->Events.end())
		return;

	int index = 0;
	for (auto pos = file->Events.begin(); pos != it; ++pos)
		++index;

	EditOp op;
	op.kind = EditOp::DeleteLine;
	op.line_index = index;
	op.saved_line = std::make_shared<AssDialogue>(*line);

	if (focused_extra == line)
		focused_extra = nullptr;
	file->Events.erase(it);
	delete line;

	RenumberLines();
	undo_stack.push_back(std::move(op));
	redo_stack.clear();
	coalesce_line = nullptr;
	UpdateModified();
	RebuildAlignment();
	NotifyRowsChanged();
}

void SecondarySubs::Undo() {
	if (undo_stack.empty())
		return;

	EditOp entry = std::move(undo_stack.back());
	undo_stack.pop_back();
	coalesce_line = nullptr;

	bool rows_changed = false;
	if (entry.kind == EditOp::DeleteLine) {
		int line_count = 0;
		for (auto pos = file->Events.begin(); pos != file->Events.end(); ++pos)
			++line_count;
		int insert_pos = std::clamp(entry.line_index, 0, line_count);
		auto it = file->Events.begin();
		std::advance(it, insert_pos);
		AssDialogue *restored = new AssDialogue(*entry.saved_line);
		file->Events.insert(it, *restored);
		RenumberLines();
		RebuildAlignment();

		focused_extra = nullptr;
		for (auto const& row : alignment) {
			if (!row.main_line && row.secondary_line == restored) {
				focused_extra = restored;
				break;
			}
		}
		rows_changed = true;
	}
	else if (entry.line) {
		entry.line->Text = boost::flyweight<std::string>(entry.before);
	}

	redo_stack.push_back(std::move(entry));
	UpdateModified();
	if (rows_changed)
		NotifyRowsChanged();
	else
		AnnounceChange();
}

void SecondarySubs::Redo() {
	if (redo_stack.empty())
		return;

	EditOp entry = std::move(redo_stack.back());
	redo_stack.pop_back();
	coalesce_line = nullptr;

	bool rows_changed = false;
	if (entry.kind == EditOp::DeleteLine) {
		auto it = file->Events.begin();
		int line_count = 0;
		for (auto pos = file->Events.begin(); pos != file->Events.end(); ++pos)
			++line_count;
		if (entry.line_index >= 0 && entry.line_index < line_count) {
			std::advance(it, entry.line_index);
			AssDialogue *target = &*it;
			if (focused_extra == target)
				focused_extra = nullptr;
			file->Events.erase(it);
			delete target;
			RenumberLines();
			RebuildAlignment();
			rows_changed = true;
		}
	}
	else if (entry.line) {
		entry.line->Text = boost::flyweight<std::string>(entry.after);
	}

	undo_stack.push_back(std::move(entry));
	UpdateModified();
	if (rows_changed)
		NotifyRowsChanged();
	else
		AnnounceChange();
}

void SecondarySubs::OnMainCommit(int type) {
	if (type != AssFile::COMMIT_NEW &&
		!(type & (AssFile::COMMIT_ORDER | AssFile::COMMIT_DIAG_ADDREM | AssFile::COMMIT_DIAG_TIME)))
		return;
	if (!loaded)
		return;

	RebuildAlignment();
	NotifyRowsChanged();
}

void SecondarySubs::OnToleranceChanged(agi::OptionValue const&) {
	if (!loaded)
		return;

	RebuildAlignment();
	NotifyRowsChanged();
}

void SecondarySubs::RebuildAlignment() {
	matches.clear();
	alignment.clear();
	if (!loaded)
		return;

	const size_t total_rows = context->ass->Events.size();
	matches.assign(total_rows, MatchInfo{});

	std::vector<AssDialogue *> main_all;
	std::vector<AssDialogue const *> main_lines;
	std::vector<int> main_rows;
	int row = 0;
	for (auto& line : context->ass->Events) {
		main_all.push_back(&line);
		if (!line.Comment) {
			main_lines.push_back(&line);
			main_rows.push_back(row);
		}
		++row;
	}

	std::vector<AssDialogue *> sec_all;
	std::vector<AssDialogue *> sec_lines;
	std::vector<int> sec_line_rows;
	row = 0;
	for (auto& line : file->Events) {
		sec_all.push_back(&line);
		if (!line.Comment) {
			sec_lines.push_back(&line);
			sec_line_rows.push_back(row);
		}
		++row;
	}

	const size_t n = main_lines.size();
	const size_t m = sec_lines.size();
	std::vector<int> matched_sec_row(total_rows, -1);

	if (n > 0 && m > 0) {
		int tolerance = OPT_GET("Subtitle/Secondary/Match Tolerance")->GetInt();
		if (tolerance < 0)
			tolerance = 0;

		std::vector<int> m_starts(n), m_ends(n), s_starts(m), s_ends(m);
		for (size_t i = 0; i < n; ++i) {
			m_starts[i] = main_lines[i]->Start.GetMilliseconds();
			m_ends[i] = main_lines[i]->End.GetMilliseconds();
		}
		for (size_t j = 0; j < m; ++j) {
			s_starts[j] = sec_lines[j]->Start.GetMilliseconds();
			s_ends[j] = sec_lines[j]->End.GetMilliseconds();
		}

		auto apply_match = [&](size_t i, size_t j) {
			int ds = 0, de = 0;
			int score = ScorePair(m_starts[i], m_ends[i], s_starts[j], s_ends[j], tolerance, ds, de);
			matches[main_rows[i]] = MatchInfo{ sec_lines[j], score, ds, de };
			matched_sec_row[main_rows[i]] = sec_line_rows[j];
		};

		const int loose = std::max(tolerance * 3, 1000);

		// For very large files fall back to a linear greedy pass to avoid an
		// impractical dynamic-programming table.
		if (static_cast<uint64_t>(n) * static_cast<uint64_t>(m) > 50000000ULL) {
			size_t next = 0;
			for (size_t i = 0; i < n; ++i) {
				int best_j = -1;
				int best_score = 0;
				for (size_t j = next; j < m; ++j) {
					if (s_starts[j] > m_starts[i] + loose)
						break;
					int ds = 0, de = 0;
					int score = ScorePair(m_starts[i], m_ends[i], s_starts[j], s_ends[j], tolerance, ds, de);
					if (score > best_score) {
						best_score = score;
						best_j = static_cast<int>(j);
					}
				}
				if (best_j >= 0) {
					apply_match(i, static_cast<size_t>(best_j));
					next = static_cast<size_t>(best_j) + 1;
				}
			}
		}
		else {
			// Monotonic sequence alignment: lines keep their order, gaps on
			// either side are free, and each match earns its similarity score.
			std::vector<unsigned char> back(n * m, 0);
			std::vector<int> prev(m + 1, 0), cur(m + 1, 0);

			for (size_t i = 1; i <= n; ++i) {
				cur[0] = 0;
				const int ms = m_starts[i - 1];
				const int me = m_ends[i - 1];
				for (size_t j = 1; j <= m; ++j) {
					int best = prev[j];
					unsigned char dir = 2; // skip this main line
					if (cur[j - 1] > best) {
						best = cur[j - 1];
						dir = 3; // skip this secondary line
					}
					if (std::abs(ms - s_starts[j - 1]) <= loose) {
						int ds = 0, de = 0;
						int score = ScorePair(ms, me, s_starts[j - 1], s_ends[j - 1], tolerance, ds, de);
						if (score > 0) {
							int candidate = prev[j - 1] + score;
							if (candidate > best) {
								best = candidate;
								dir = 1; // matched pair
							}
						}
					}
					cur[j] = best;
					back[(i - 1) * m + (j - 1)] = dir;
				}
				prev.swap(cur);
			}

			size_t i = n, j = m;
			while (i > 0 && j > 0) {
				unsigned char dir = back[(i - 1) * m + (j - 1)];
				if (dir == 1) {
					apply_match(i - 1, j - 1);
					--i;
					--j;
				}
				else if (dir == 2) {
					--i;
				}
				else {
					--j;
				}
			}
		}
	}

	// Build the ordered combined alignment. Matched pairs stay together; lines
	// unmatched on either side are merged chronologically in the gaps so they
	// remain visible as blank rows on the opposite pane.
	auto emit_gap = [&](int m_begin, int m_end, int s_begin, int s_end) {
		int mi = m_begin;
		int si = s_begin;
		auto skip_sec_comments = [&] {
			while (si < s_end && sec_all[si]->Comment)
				++si;
		};
		skip_sec_comments();
		while (mi < m_end || si < s_end) {
			bool take_main;
			if (mi >= m_end)
				take_main = false;
			else if (si >= s_end)
				take_main = true;
			else
				take_main = main_all[mi]->Start.GetMilliseconds() <= sec_all[si]->Start.GetMilliseconds();
			if (take_main) {
				alignment.push_back(AlignedRow{ main_all[mi], nullptr });
				++mi;
			}
			else {
				alignment.push_back(AlignedRow{ nullptr, sec_all[si] });
				++si;
				skip_sec_comments();
			}
		}
	};

	int m_prev = 0;
	int s_prev = 0;
	for (int mr = 0; mr < static_cast<int>(total_rows); ++mr) {
		if (matched_sec_row[mr] < 0)
			continue;
		emit_gap(m_prev, mr, s_prev, matched_sec_row[mr]);
		alignment.push_back(AlignedRow{ main_all[mr], matches[mr].line });
		m_prev = mr + 1;
		s_prev = matched_sec_row[mr] + 1;
	}
	emit_gap(m_prev, static_cast<int>(main_all.size()), s_prev, static_cast<int>(sec_all.size()));
}
