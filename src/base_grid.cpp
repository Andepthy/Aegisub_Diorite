// Copyright (c) 2006, Rodrigo Braz Monteiro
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

#include "base_grid.h"

#include "include/aegisub/context.h"
#include "include/aegisub/hotkey.h"
#include "include/aegisub/menu.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "audio_box.h"
#include "command/command.h"
#include "compat.h"
#include "fold_controller.h"
#include "grid_column.h"
#include "options.h"
#include "project.h"
#include "secondary_subs.h"
#include "utils.h"
#include "selection_controller.h"
#include "subs_controller.h"
#include "subs_edit_box.h"
#include "video_controller.h"

#include <libaegisub/make_unique.h>
#include <libaegisub/util.h>

#include <algorithm>

#include <wx/dc.h>
#include <wx/dcbuffer.h>
#include <wx/intl.h>
#include <wx/menu.h>
#include <wx/scrolbar.h>
#include <wx/sizer.h>

// Check menu.h for id range allocation before editing this enum
enum {
	GRID_SCROLLBAR = 1730,
	MENU_SHOW_COL = (wxID_HIGHEST + 1) + 2000 // Needs 15 IDs after this
};

BaseGrid::BaseGrid(wxWindow* parent, agi::Context *context)
: wxWindow(parent, -1, wxDefaultPosition, wxDefaultSize, wxWANTS_CHARS | (OPT_GET("App/Dark Mode")->GetBool() ? wxBORDER_SIMPLE : wxSUNKEN_BORDER))
, scrollBar(new wxScrollBar(this, GRID_SCROLLBAR, wxDefaultPosition, wxDefaultSize, wxSB_VERTICAL))
, context(context)
, columns(GetGridColumns())
, columns_visible(OPT_GET("Subtitle/Grid/Column")->GetListBool())
, seek_listener(context->videoController->AddSeekListener(&BaseGrid::OnSeek, this))
{
	scrollBar->SetScrollbar(0,10,100,10);

	auto scrollbarpositioner = new wxBoxSizer(wxHORIZONTAL);
	scrollbarpositioner->AddStretchSpacer();
	scrollbarpositioner->Add(scrollBar, 0, wxEXPAND, 0);

	SetSizerAndFit(scrollbarpositioner);

	SetBackgroundStyle(wxBG_STYLE_PAINT);

	for (size_t i : agi::util::range(std::min(columns_visible.size(), columns.size()))) {
		if (!columns_visible[i])
			columns[i]->SetVisible(false);
	}

	UpdateStyle();
	OnHighlightVisibleChange(*OPT_GET("Subtitle/Grid/Highlight Subtitles in Frame"));

	connections = agi::signal::make_vector({
		context->ass->AddCommitListener(&BaseGrid::OnSubtitlesCommit, this),
		context->secondarySubs->AddChangeListener([this] { Refresh(false); }),
		context->secondarySubs->AddRowsChangedListener(&BaseGrid::OnSecondaryRowsChanged, this),

		context->selectionController->AddActiveLineListener(&BaseGrid::OnActiveLineChanged, this),
		context->selectionController->AddSelectionListener([&]{ Refresh(false); }),

		OPT_SUB("Subtitle/Grid/Font Face", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Subtitle/Grid/Font Size", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Active Border", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Background/Background", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Background/Comment", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Background/Inframe", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Background/Selected Comment", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Background/Selection", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Background/Open Fold", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Background/Closed Fold", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Collision", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Header", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Left Column", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Lines", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Selection", &BaseGrid::UpdateStyle, this),
		OPT_SUB("Colour/Subtitle Grid/Standard", &BaseGrid::UpdateStyle, this),

		OPT_SUB("Subtitle/Grid/Highlight Subtitles in Frame", &BaseGrid::OnHighlightVisibleChange, this),
		OPT_SUB("Subtitle/Grid/Hide Overrides", [&](agi::OptionValue const&) { Refresh(false); }),
	});

	Bind(wxEVT_CONTEXT_MENU, &BaseGrid::OnContextMenu, this);
}

BaseGrid::~BaseGrid() { }

BEGIN_EVENT_TABLE(BaseGrid,wxWindow)
	EVT_PAINT(BaseGrid::OnPaint)
	EVT_SIZE(BaseGrid::OnSize)
	EVT_COMMAND_SCROLL(GRID_SCROLLBAR,BaseGrid::OnScroll)
	EVT_MOUSE_EVENTS(BaseGrid::OnMouseEvent)
	EVT_KEY_DOWN(BaseGrid::OnKeyDown)
	EVT_CHAR_HOOK(BaseGrid::OnCharHook)
	EVT_MENU_RANGE(MENU_SHOW_COL,MENU_SHOW_COL+15,BaseGrid::OnShowColMenu)
END_EVENT_TABLE()

void BaseGrid::OnSubtitlesCommit(int type) {
	if (type == AssFile::COMMIT_NEW || type & AssFile::COMMIT_ORDER || type & AssFile::COMMIT_DIAG_ADDREM || type & AssFile::COMMIT_FOLD)
		UpdateMaps();

	if (type & AssFile::COMMIT_DIAG_META || type & AssFile::COMMIT_DIAG_TIME) {
		SetColumnWidths();
		Refresh(false);
	} else if (type & AssFile::COMMIT_DIAG_TEXT) {
		if (context->secondarySubs && context->secondarySubs->IsLoaded())
			Refresh(false);
		else {
			for (auto const& rect : text_refresh_rects)
				RefreshRect(rect, false);
		}
	}
}

void BaseGrid::OnShowColMenu(wxCommandEvent &event) {
	int item = event.GetId() - MENU_SHOW_COL;
	bool new_value = !columns_visible[item];

	columns_visible.resize(columns.size(), true);
	columns_visible[item] = new_value;
	OPT_SET("Subtitle/Grid/Column")->SetListBool(columns_visible);
	columns[item]->SetVisible(new_value);

	SetColumnWidths();

	Refresh(false);
}

void BaseGrid::OnHighlightVisibleChange(agi::OptionValue const& opt) {
	if (opt.GetBool())
		seek_listener.Unblock();
	else
		seek_listener.Block();
}

void BaseGrid::UpdateStyle() {
	wxString fontname = FontFace("Subtitle/Grid");
	if (fontname.empty()) fontname = "Tahoma";
	font.SetFaceName(fontname);
	font.SetPointSize(OPT_GET("Subtitle/Grid/Font Size")->GetInt());
	font.SetWeight(wxFONTWEIGHT_NORMAL);

	wxClientDC dc(this);
	dc.SetFont(font);

	// Set line height
	lineHeight = dc.GetCharHeight() + 4;

	// Set row brushes
	row_colors.Default.SetColour(to_wx(OPT_GET("Colour/Subtitle Grid/Background/Background")->GetColor()));
	row_colors.Header.SetColour(to_wx(OPT_GET("Colour/Subtitle Grid/Header")->GetColor()));
	row_colors.Selection.SetColour(to_wx(OPT_GET("Colour/Subtitle Grid/Background/Selection")->GetColor()));
	row_colors.Comment.SetColour(to_wx(OPT_GET("Colour/Subtitle Grid/Background/Comment")->GetColor()));
	row_colors.Visible.SetColour(to_wx(OPT_GET("Colour/Subtitle Grid/Background/Inframe")->GetColor()));
	row_colors.SelectedComment.SetColour(to_wx(OPT_GET("Colour/Subtitle Grid/Background/Selected Comment")->GetColor()));
	row_colors.FoldOpen.SetColour(to_wx(OPT_GET("Colour/Subtitle Grid/Background/Open Fold")->GetColor()));
	row_colors.FoldClosed.SetColour(to_wx(OPT_GET("Colour/Subtitle Grid/Background/Closed Fold")->GetColor()));
	row_colors.LeftCol.SetColour(to_wx(OPT_GET("Colour/Subtitle Grid/Left Column")->GetColor()));

	if (width_helper)
		width_helper->ClearCache();

	SetColumnWidths();

	AdjustScrollbar();
	Refresh(false);
}

void BaseGrid::UpdateMaps() {
	index_line_map.clear();
	vis_index_line_map.clear();

	for (auto& curdiag : context->ass->Events)
		index_line_map.push_back(&curdiag);

	if (!context->ass->Events.empty()) {
		for (AssDialogue *curdiag = &*context->ass->Events.begin(); curdiag != nullptr; curdiag = curdiag->Fold.getNextVisible())
			vis_index_line_map.push_back(&*curdiag);
	}

	RebuildViewRows();
	if (AssDialogue *active = context->selectionController->GetActiveLine()) {
		int view_row = MainRowToView(active->Row);
		if (view_row >= 0)
			extendRow = view_row;
	}
	SetColumnWidths();
	AdjustScrollbar();
	Refresh(false);
}

void BaseGrid::OnSecondaryRowsChanged() {
	UpdateMaps();
}

void BaseGrid::RebuildViewRows() {
	view_rows.clear();
	main_row_to_view.assign(index_line_map.size(), -1);

	const bool has_secondary = context->secondarySubs && context->secondarySubs->IsLoaded();
	if (!has_secondary) {
		for (AssDialogue *line : vis_index_line_map) {
			if (line->Row >= 0 && static_cast<size_t>(line->Row) < main_row_to_view.size())
				main_row_to_view[line->Row] = static_cast<int>(view_rows.size());
			view_rows.push_back(GridRow{ line, nullptr });
		}
		return;
	}

	std::vector<char> main_visible(main_row_to_view.size(), 0);
	for (AssDialogue *line : vis_index_line_map) {
		if (line->Row >= 0 && static_cast<size_t>(line->Row) < main_visible.size())
			main_visible[line->Row] = 1;
	}

	bool have_anchor = false;
	bool anchor_visible = true;
	for (auto const& aligned : context->secondarySubs->Alignment()) {
		if (aligned.main_line) {
			int row = aligned.main_line->Row;
			bool visible = row >= 0 && static_cast<size_t>(row) < main_visible.size() && main_visible[row];
			have_anchor = true;
			anchor_visible = visible;
			if (!visible)
				continue;
			main_row_to_view[row] = static_cast<int>(view_rows.size());
			view_rows.push_back(GridRow{ aligned.main_line, aligned.secondary_line });
		}
		else if (aligned.secondary_line) {
			// Secondary-only rows follow their preceding main row; leading ones
			// are shown as long as the main grid has any visible row.
			bool include = have_anchor ? anchor_visible : !vis_index_line_map.empty();
			if (include)
				view_rows.push_back(GridRow{ nullptr, aligned.secondary_line });
		}
	}
}

void BaseGrid::OnActiveLineChanged(AssDialogue *new_active) {
	if (context->secondarySubs && context->secondarySubs->FocusedExtra())
		context->secondarySubs->SetFocusedExtra(nullptr);
	if (new_active) {
		int view_row = MainRowToView(new_active->Row);
		if (new_active->Row != active_row && view_row >= 0)
			MakeVisRowVisible(view_row);
		extendRow = view_row;
		active_row = new_active->Row;
		Refresh(false);
	}
	else
		active_row = -1;
}

int BaseGrid::MainRowToView(int main_row) const {
	if (main_row < 0 || static_cast<size_t>(main_row) >= main_row_to_view.size())
		return -1;
	return main_row_to_view[main_row];
}

void BaseGrid::MakeRowVisible(int row) {
	int view_row = MainRowToView(row);
	if (view_row >= 0)
		MakeVisRowVisible(view_row);
}

void BaseGrid::MakeVisRowVisible(int row) {
	int h = GetClientSize().GetHeight();

	if (row < yPos + 1)
		ScrollTo(row - 1);
	else if (row > yPos + h/lineHeight - 3)
		ScrollTo(row - h/lineHeight + 3);
}

void BaseGrid::SelectRow(int row, bool addToSelected, bool select) {
	if (row < 0 || static_cast<size_t>(row) >= view_rows.size()) return;

	AssDialogue *line = view_rows[row].main;
	if (!line) return;

	if (context->secondarySubs)
		context->secondarySubs->SetFocusedExtra(nullptr);

	if (!addToSelected) {
		context->selectionController->SetSelectedSet(Selection{line});
		return;
	}

	bool selected = !!context->selectionController->GetSelectedSet().count(line);
	if (select != selected) {
		auto selection = context->selectionController->GetSelectedSet();
		if (select)
			selection.insert(line);
		else
			selection.erase(line);
		context->selectionController->SetSelectedSet(std::move(selection));
	}
}

void BaseGrid::OnSeek() {
	int lines = GetClientSize().GetHeight() / lineHeight + 1;
	lines = mid(0, lines, GetVisRows() - yPos);

	auto it = begin(visible_rows);
	for (int i : boost::irange(yPos, yPos + lines)) {
		AssDialogue *main_line = view_rows[i].main;
		if (main_line && IsDisplayed(main_line)) {
			if (it == end(visible_rows) || *it != i) {
				Refresh(false);
				return;
			}
			++it;
		}
	}
	if (it != end(visible_rows))
		Refresh(false);
}

void BaseGrid::OnPaint(wxPaintEvent &) {
	const bool show_secondary = context->secondarySubs && context->secondarySubs->IsLoaded();

	int client_w = 0, h = 0;
	GetClientSize(&client_w, &h);
	const int w = client_w - scrollBar->GetSize().GetWidth();

	const int divider = show_secondary ? 1 : 0;
	const int pane_w = show_secondary ? mid(0, (w - divider) / 2, w) : w;
	const int right_x = show_secondary ? pane_w + divider : w;

	// Find which columns in each pane need to be repainted
	std::vector<char> paint_left(columns.size(), false);
	std::vector<char> paint_right(columns.size(), false);
	bool any_left = false;
	bool any_right = false;
	for (wxRegionIterator region(GetUpdateRegion()); region; ++region) {
		wxRect updrect = region.GetRect();
		int x = 0;
		for (size_t i : agi::util::range(columns.size())) {
			int width = columns[i]->Width();
			if (width && x < pane_w) {
				int visible_width = std::min(width, pane_w - x);
				if (updrect.x < x + visible_width && updrect.x + updrect.width > x) {
					paint_left[i] = true;
					any_left = true;
				}
				if (show_secondary) {
					int secondary_x = right_x + x;
					if (updrect.x < secondary_x + visible_width && updrect.x + updrect.width > secondary_x) {
						paint_right[i] = true;
						any_right = true;
					}
				}
			}
			x += width;
		}
	}

	// With the split view both panes are always repainted in full so that the
	// two halves stay consistent even for partial invalidations.
	if (show_secondary) {
		paint_left.assign(columns.size(), false);
		paint_right.assign(columns.size(), false);
		any_left = any_right = false;
		int x = 0;
		for (size_t i : agi::util::range(columns.size())) {
			int width = columns[i]->Width();
			if (width && x < pane_w) {
				paint_left[i] = true;
				paint_right[i] = true;
				any_left = any_right = true;
			}
			x += width;
		}
	}

	if (!any_left && !any_right) return;

	wxAutoBufferedPaintDC dc(this);
	dc.SetFont(font);

	dc.SetBackground(row_colors.Default);
	dc.Clear();

	const int grid_x = columns[0]->Width();

	// Draw labels for both panes
	dc.SetPen(*wxTRANSPARENT_PEN);
	dc.SetBrush(row_colors.LeftCol);
	if (grid_x > 0) {
		dc.DrawRectangle(0, lineHeight, std::min(grid_x, pane_w), h - lineHeight);
		if (show_secondary)
			dc.DrawRectangle(right_x, lineHeight, std::min(grid_x, pane_w), h - lineHeight);
	}

	// Row colors
	wxColour text_standard(to_wx(OPT_GET("Colour/Subtitle Grid/Standard")->GetColor()));
	wxColour text_selection(to_wx(OPT_GET("Colour/Subtitle Grid/Selection")->GetColor()));
	wxColour text_collision(to_wx(OPT_GET("Colour/Subtitle Grid/Collision")->GetColor()));
	wxPen grid_pen(to_wx(OPT_GET("Colour/Subtitle Grid/Lines")->GetColor()));

	auto paint_text = [&](wxString const& str, int x, int y, int col) {
		int left = x + 4;
		if (columns[col]->Centered()) {
			wxSize ext = dc.GetTextExtent(str);
			left += (columns[col]->Width() - 6 - ext.GetWidth()) / 2;
		}

		dc.DrawText(str, left, y + 2);
	};

	const auto active_line = context->selectionController->GetActiveLine();
	auto const& selection = context->selectionController->GetSelectedSet();
	AssDialogue *focused_extra = context->secondarySubs ? context->secondarySubs->FocusedExtra() : nullptr;
	const int drawPerScreen = h / lineHeight + 1;
	const int nDraw = mid(0, drawPerScreen, GetVisRows() - yPos);

	auto paint_pane = [&](int origin, bool secondary_pane, std::vector<char> const& paint_columns) {
		if (pane_w <= 0) return;

		wxDCClipper clip(dc, wxRect(origin, 0, pane_w, h));
		if (!secondary_pane)
			visible_rows.clear();

		// Paint header
		{
			dc.SetTextForeground(text_standard);
			dc.SetBrush(row_colors.Header);
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.DrawRectangle(origin, 0, pane_w, lineHeight);

			int x = 0;
			for (size_t i : agi::util::range(columns.size())) {
				if (paint_columns[i])
					paint_text(columns[i]->Header(), origin + x, 0, i);
				x += columns[i]->Width();
			}

			dc.SetPen(grid_pen);
			dc.DrawLine(origin, lineHeight, origin + pane_w, lineHeight);
			dc.SetPen(*wxTRANSPARENT_PEN);
		}

		// Paint the rows
		for (int i : agi::util::range(nDraw)) {
			if (i + yPos >= static_cast<int>(view_rows.size()))
				break;
			const GridRow& view_row = view_rows[i + yPos];
			AssDialogue *curDiag = view_row.main;
			AssDialogue *secDiag = view_row.secondary;
			wxBrush color = row_colors.Default;

			bool inSel = curDiag && !!selection.count(curDiag);
			bool extra_selected = secDiag && focused_extra == secDiag;
			if (!secondary_pane) {
				if (!curDiag) {
					if (extra_selected && focused_extra)
						color = row_colors.Selection;
				}
				else {
					if (inSel && curDiag->Comment)
						color = row_colors.SelectedComment;
					else if (inSel)
						color = row_colors.Selection;
					else if (curDiag->Comment)
						color = row_colors.Comment;

					if (OPT_GET("Subtitle/Grid/Highlight Subtitles in Frame")->GetBool() && IsDisplayed(curDiag)) {
						if (color == row_colors.Default)
							color = row_colors.Visible;
						visible_rows.push_back(i + yPos);
					}

					if (curDiag->Fold.hasFold() && !inSel)
						color = curDiag->Fold.isFolded() ? row_colors.FoldClosed : row_colors.FoldOpen;
				}
			}
			else {
				if (secDiag) {
					if (extra_selected || inSel)
						color = row_colors.Selection;
					else if (secDiag->Comment)
						color = row_colors.Comment;
				}
			}

			dc.SetBrush(color);

			// Draw row background color
			if (color != row_colors.Default && pane_w > grid_x) {
				dc.SetPen(*wxTRANSPARENT_PEN);
				dc.DrawRectangle(origin + grid_x, (i + 1) * lineHeight + 1, pane_w - grid_x, lineHeight);
			}

			if (!secondary_pane) {
				if (!curDiag) {
					dc.SetTextForeground(text_standard);
				}
				else if (active_line != curDiag && curDiag->CollidesWith(active_line))
					dc.SetTextForeground(text_collision);
				else if (inSel)
					dc.SetTextForeground(text_selection);
				else
					dc.SetTextForeground(text_standard);
			}
			else {
				if (extra_selected || inSel)
					dc.SetTextForeground(text_selection);
				else
					dc.SetTextForeground(text_standard);
			}

			// Draw text
			int x = 0;
			int y = (i + 1) * lineHeight;
			for (size_t j : agi::util::range(columns.size())) {
				if (paint_columns[j]) {
					if (!secondary_pane) {
						if (curDiag)
							columns[j]->Paint(dc, origin + x, y, curDiag, context);
					}
					else if (secDiag)
						columns[j]->Paint(dc, origin + x, y, secDiag, context);
				}
				x += columns[j]->Width();
			}

			// Draw grid line
			dc.SetPen(grid_pen);
			dc.DrawLine(origin, y + lineHeight, origin + pane_w, y + lineHeight);
			dc.SetPen(*wxTRANSPARENT_PEN);
		}

		// Draw grid columns
		{
			int maxH = (nDraw + 1) * lineHeight;
			int x = 0;
			dc.SetPen(grid_pen);
			for (auto const& column : columns) {
				x += column->Width();
				if (x < pane_w)
					dc.DrawLine(origin + x, 0, origin + x, maxH);
			}
			dc.DrawLine(origin, 0, origin, maxH);
			dc.DrawLine(origin + pane_w, 0, origin + pane_w, maxH);
		}

		if (active_line && !focused_extra) {
			int active_vis_row = MainRowToView(active_line->Row);
			if (active_vis_row >= yPos && active_vis_row < yPos + nDraw) {
				dc.SetPen(wxPen(to_wx(OPT_GET("Colour/Subtitle Grid/Active Border")->GetColor())));
				dc.SetBrush(*wxTRANSPARENT_BRUSH);
				dc.DrawRectangle(origin, (active_vis_row - yPos + 1) * lineHeight, pane_w, lineHeight + 1);
			}
		}
	};

	if (any_left)
		paint_pane(0, false, paint_left);
	if (show_secondary && any_right)
		paint_pane(right_x, true, paint_right);
}

void BaseGrid::OnSize(wxSizeEvent &) {
	AdjustScrollbar();
	Refresh(false);
}

void BaseGrid::OnScroll(wxScrollEvent &event) {
	int newPos = event.GetPosition();
	if (yPos != newPos) {
		context->ass->Properties.scroll_position = yPos = newPos;
		Refresh(false);
	}
}

void BaseGrid::OnMouseEvent(wxMouseEvent &event) {
	int h = GetClientSize().GetHeight();
	bool shift = event.ShiftDown();
	bool alt = event.AltDown();
	bool ctrl = event.CmdDown();

	// Row that mouse is over
	bool click = event.LeftDown();
	bool dclick = event.LeftDClick();
	int row = event.GetY() / lineHeight + yPos - 1;
	if (holding && !click)
		row = mid(0, row, GetVisRows()-1);
	AssDialogue *dlg = nullptr;
	AssDialogue *sec_only = nullptr;
	if (row >= 0 && row < GetVisRows()) {
		GridRow const& view_row = view_rows[row];
		dlg = view_row.main;
		if (!view_row.main)
			sec_only = view_row.secondary;
	}
	if (!dlg && !sec_only) {
		row = 0;
		if (!view_rows.empty())
			dlg = view_rows[0].main;
	}

	// Find the column the mouse is over
	const bool show_secondary = context->secondarySubs && context->secondarySubs->IsLoaded();
	int client_w = GetClientSize().GetWidth();
	const int total_w = client_w - scrollBar->GetSize().GetWidth();
	const int pane_w = show_secondary ? mid(0, (total_w - 1) / 2, total_w) : total_w;
	const int right_x = show_secondary ? pane_w + 1 : total_w;
	const bool in_secondary = show_secondary && event.GetX() >= right_x;

	int colx = event.GetX() - (in_secondary ? right_x : 0);
	int col;
	for (col = 0; col < static_cast<int>(columns.size()); col++) {
		int w = columns[col]->Width();
		if (colx < w) {
			break;
		}
		colx -= w;
	}
	if (col >= static_cast<int>(columns.size()))
		col = static_cast<int>(columns.size()) - 1;

	if (event.ButtonDown() && OPT_GET("Subtitle/Grid/Focus Allow")->GetBool())
		SetFocus();

	if (holding) {
		if (!event.LeftIsDown()) {
			if (dlg)
				MakeVisRowVisible(row);
			holding = false;
			ReleaseMouse();
		}
		else {
			// Only scroll if the mouse has moved to a different row to avoid
			// scrolling on sloppy clicks
			if (row != extendRow) {
				if (row <= yPos)
					ScrollTo(yPos - 3);
				// When dragging down we give a 3 row margin to make it easier
				// to see what's going on, but we don't want to scroll down if
				// the user clicks on the bottom row and drags up
				else if (row > yPos + h / lineHeight - (row > extendRow ? 3 : 1))
					ScrollTo(yPos + 3);
			}
		}
	}
	else if (click && dlg) {
		holding = true;
		CaptureMouse();
	}

	if (dlg && !in_secondary && columns[col]->OnMouseEvent(dlg, context, event)) {
		return;
	}

	// Clicking a secondary-only gap row selects that secondary line for editing
	if ((click || dclick) && sec_only && !holding && !shift && !ctrl && !alt) {
		context->selectionController->SetSelectedSet({});
		if (context->secondarySubs)
			context->secondarySubs->SetFocusedExtra(sec_only);
		if (dclick) {
			context->videoController->JumpToTime(sec_only->Start);
		}
		return;
	}

	if ((click || holding || dclick) && dlg) {
		int old_extend = extendRow;

		// SetActiveLine will scroll the grid if the row is only half-visible,
		// but we don't want to scroll until the mouse moves or the button is
		// released, to avoid selecting multiple lines on a click
		int old_y_pos = yPos;
		if (click || dclick) {
			if (context->secondarySubs)
				context->secondarySubs->SetFocusedExtra(nullptr);
		}
		context->selectionController->SetActiveLine(dlg);
		ScrollTo(old_y_pos);
		extendRow = row;

		auto const& selection = context->selectionController->GetSelectedSet();

		// Toggle selected
		if (click && ctrl && !shift && !alt) {
			bool isSel = !!selection.count(dlg);
			if (isSel && selection.size() == 1) return;
			SelectRow(row, true, !isSel);
			return;
		}

		// Normal click
		if ((click || dclick) && !shift && !ctrl && !alt) {
			if (dclick) {
				context->audioBox->ScrollToActiveLine();
				context->videoController->JumpToTime(dlg->Start);
			}
			SelectRow(row, false);
			return;
		}

		// Change active line only
		if (click && !shift && !ctrl && alt)
			return;

		// Block select
		if ((click && shift && !alt) || holding) {
			extendRow = old_extend;
			int i1 = row;
			int i2 = extendRow;
			if (i2 < 0)
				i2 = i1;
			if (i1 > i2)
				std::swap(i1, i2);
			i1 = std::max(i1, 0);
			i2 = std::min(i2, GetVisRows() - 1);

			// Toggle each
			Selection newsel;
			if (ctrl) newsel = selection;
			for (int i = i1; i <= i2; i++) {
				if (view_rows[i].main)
					newsel.insert(view_rows[i].main);
			}
			context->selectionController->SetSelectedSet(std::move(newsel));
			return;
		}

		return;
	}

	// Mouse wheel
	if (event.GetWheelRotation() != 0) {
		if (ForwardMouseWheelEvent(this, event)) {
			int step = shift ? h / lineHeight - 2 : 3;
			scrollWheelProgress += event.GetWheelRotation();
			ScrollTo(yPos - step * (scrollWheelProgress / event.GetWheelDelta()));
			scrollWheelProgress %= event.GetWheelDelta();
		}
		return;
	}

	event.Skip();
}

void BaseGrid::OnContextMenu(wxContextMenuEvent &evt) {
	wxPoint pos = evt.GetPosition();
	const bool show_secondary = context->secondarySubs && context->secondarySubs->IsLoaded();

	// Right-clicking a secondary row operates on that secondary subtitle line.
	if (show_secondary && pos != wxDefaultPosition) {
		wxPoint client = ScreenToClient(pos);
		int total_w = GetClientSize().GetWidth() - scrollBar->GetSize().GetWidth();
		int pane_w = mid(0, (total_w - 1) / 2, total_w);
		int right_x = pane_w + 1;
		if (client.x >= right_x && client.y > lineHeight) {
			int row = client.y / lineHeight + yPos - 1;
			if (row >= 0 && row < GetVisRows() && view_rows[row].secondary) {
				AssDialogue *sec_line = view_rows[row].secondary;
				context->selectionController->SetSelectedSet({});
				if (!view_rows[row].main)
					context->secondarySubs->SetFocusedExtra(sec_line);

				wxMenu menu;
				int id_delete = wxWindow::NewControlId();
				cmd::Command *delete_cmd = cmd::get("edit/line/delete");
				menu.Append(id_delete, delete_cmd ? delete_cmd->StrDisplay(context) : _("Delete Lines"));
				menu.Bind(wxEVT_MENU, [this, sec_line](wxCommandEvent&) {
					if (!context->secondarySubs)
						return;
					context->secondarySubs->DeleteLine(sec_line);
					if (context->subsEditBox)
						context->subsEditBox->FocusSecondaryEditor();
				}, id_delete);
				PopupMenu(&menu);
				wxWindow::UnreserveControlId(id_delete, 1);
				return;
			}
		}
	}

	if (pos == wxDefaultPosition || ScreenToClient(pos).y > lineHeight) {
		if (!context_menu) context_menu = menu::GetMenu("grid_context", (wxID_HIGHEST + 1) + 8000, context);
		menu::OpenPopupMenu(context_menu.get(), this);
	}
	else {
		wxMenu menu;
		for (size_t i : agi::util::range(columns.size())) {
			if (columns[i]->CanHide())
				menu.Append(MENU_SHOW_COL + i, columns[i]->Description(), "", wxITEM_CHECK)->Check(columns[i]->Visible());
		}
		PopupMenu(&menu);
	}
}

void BaseGrid::ScrollTo(int y) {
	int nextY = mid(0, y, GetVisRows() - 1);
	if (yPos != nextY) {
		context->ass->Properties.scroll_position = yPos = nextY;
		scrollBar->SetThumbPosition(yPos);
		Refresh(false);
	}
}

void BaseGrid::AdjustScrollbar() {
	wxSize clientSize = GetClientSize();
	wxSize scrollbarSize = scrollBar->GetSize();

	scrollBar->Freeze();
	scrollBar->SetSize(clientSize.GetWidth() - scrollbarSize.GetWidth(), 0, scrollbarSize.GetWidth(), clientSize.GetHeight());

	if (GetVisRows() <= 1) {
		yPos = 0;
		scrollBar->Enable(false);
		scrollBar->Thaw();
		return;
	}

	if (!scrollBar->IsEnabled())
		scrollBar->Enable(true);

	int drawPerScreen = clientSize.GetHeight() / lineHeight;
	int rows = GetVisRows();

	context->ass->Properties.scroll_position = yPos = mid(0, yPos, rows - 1);

	scrollBar->SetScrollbar(yPos, drawPerScreen, rows + drawPerScreen - 1, drawPerScreen - 2, true);
	scrollBar->Thaw();
}

void BaseGrid::SetColumnWidths() {
	int w, h;
	GetClientSize(&w, &h);

	// DC for text extents test
	wxClientDC dc(this);
	dc.SetFont(font);

	text_refresh_rects.clear();
	int x = 0;

	if (!width_helper)
		width_helper = agi::make_unique<WidthHelper>();
	width_helper->SetDC(&dc);

	for (auto const& column : columns) {
		column->UpdateWidth(context, *width_helper);
		if (column->Width() && column->RefreshOnTextChange())
			text_refresh_rects.emplace_back(x, 0, column->Width(), h);
		x += column->Width();
	}
	width_helper->Age();
}

AssDialogue *BaseGrid::GetDialogue(int n) const {
	if (static_cast<size_t>(n) >= index_line_map.size()) return nullptr;
	return index_line_map[n];
}

AssDialogue *BaseGrid::GetVisDialogue(int n) const {
	if (n < 0 || static_cast<size_t>(n) >= view_rows.size()) return nullptr;
	return view_rows[n].main;
}

int BaseGrid::VisRowToRow(int n) const {
	if (n < 0 || static_cast<size_t>(n) >= view_rows.size()) return -1;
	AssDialogue *d = view_rows[n].main;
	return d != nullptr ? d->Row : -1;
}

bool BaseGrid::IsDisplayed(const AssDialogue *line) const {
	if (!context->project->VideoProvider()) return false;
	int frame = context->videoController->GetFrameN();
	return context->project->Timecodes().FrameAtTime(line->Start, agi::vfr::START) <= frame
		&& context->project->Timecodes().FrameAtTime(line->End, agi::vfr::END) >= frame;
}

void BaseGrid::OnCharHook(wxKeyEvent &event) {
	if (hotkey::check("Subtitle Grid", context, event))
		return;

	int key = event.GetKeyCode();

	if (key == WXK_UP || key == WXK_DOWN ||
		key == WXK_PAGEUP || key == WXK_PAGEDOWN ||
		key == WXK_HOME || key == WXK_END)
	{
		event.Skip();
		return;
	}

	hotkey::check("Audio", context, event);
}

void BaseGrid::OnKeyDown(wxKeyEvent &event) {
	int w,h;
	GetClientSize(&w, &h);

	int key = event.GetKeyCode();
	bool ctrl = event.CmdDown();
	bool alt = event.AltDown();
	bool shift = event.ShiftDown();

	int dir = 0;
	int step = 1;
	if (key == WXK_UP) dir = -1;
	else if (key == WXK_DOWN) dir = 1;
	else if (key == WXK_PAGEUP) {
		dir = -1;
		step = h / lineHeight - 2;
	}
	else if (key == WXK_PAGEDOWN) {
		dir = 1;
		step = h / lineHeight - 2;
	}
	else if (key == WXK_HOME) {
		dir = -1;
		step = GetVisRows();
	}
	else if (key == WXK_END) {
		dir = 1;
		step = GetVisRows();
	}

	if (!dir) {
		event.Skip();
		return;
	}

	auto active_line = context->selectionController->GetActiveLine();
	int old_extend = extendRow;
	int cur = active_line ? MainRowToView(active_line->Row) : -1;
	if (cur < 0) {
		cur = 0;
		while (cur < GetVisRows() && !view_rows[cur].main)
			++cur;
	}
	if (cur >= GetVisRows()) {
		event.Skip();
		return;
	}

	// Keyboard navigation moves between main lines, skipping secondary-only
	// gap rows.
	int next = cur;
	int remaining = step;
	while (remaining > 0) {
		int cand = next + dir;
		if (cand < 0 || cand >= GetVisRows())
			break;
		next = cand;
		if (view_rows[cand].main)
			--remaining;
	}
	while (next != cur && (next < 0 || next >= GetVisRows() || !view_rows[next].main))
		next -= dir;
	if (next < 0 || next >= GetVisRows() || !view_rows[next].main) {
		event.Skip();
		return;
	}

	if (context->secondarySubs)
		context->secondarySubs->SetFocusedExtra(nullptr);
	context->selectionController->SetActiveLine(view_rows[next].main);

	// Move selection
	if (!ctrl && !shift && !alt) {
		SelectRow(next);
		return;
	}

	// Move active only
	if (alt && !shift && !ctrl)
		return;

	// Shift-selection
	if (shift && !ctrl && !alt) {
		extendRow = old_extend >= 0 ? old_extend : next;
		// Set range
		int begin = next;
		int end = extendRow;
		if (end < begin)
			std::swap(begin, end);
		begin = std::max(begin, 0);
		end = std::min(end, GetVisRows() - 1);

		// Select range
		Selection newsel;
		for (int i = begin; i <= end; i++) {
			if (view_rows[i].main)
				newsel.insert(view_rows[i].main);
		}

		context->selectionController->SetSelectedSet(std::move(newsel));

		MakeVisRowVisible(next);
		return;
	}
}

void BaseGrid::SetByFrame(bool state) {
	if (byFrame == state) return;
	byFrame = state;
	for (auto& column : columns)
		column->SetByFrame(byFrame);
	SetColumnWidths();
	Refresh(false);
}
