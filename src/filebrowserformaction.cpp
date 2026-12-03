#include "filebrowserformaction.h"

#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstring>
#include <ncurses.h>
#include <filesystem>
#include <system_error>
#include <sys/stat.h>
#include <sys/types.h>

#include "config.h"
#include "fmtstrformatter.h"
#include "logger.h"
#include "strprintf.h"
#include "utils.h"
#include "view.h"

namespace newsboat {

namespace {

int change_directory(const Filepath& path)
{
	std::error_code error;
	std::filesystem::current_path(path.to_locale_string(), error);
	return error ? -1 : 0;
}

bool get_file_metadata(const Filepath& filename,
	mode_t& mode,
	file_system::UserId& uid,
	file_system::GroupId& gid,
	std::uintmax_t& size)
{
#ifndef _WIN32
	struct stat info;
	if (::lstat(filename.to_locale_string().c_str(), &info) != 0) {
		return false;
	}
	mode = info.st_mode;
	uid = info.st_uid;
	gid = info.st_gid;
	size = static_cast<std::uintmax_t>(info.st_size);
	return true;
#else
	const std::filesystem::path path(filename.to_locale_string());
	std::error_code error;
	const auto status = std::filesystem::symlink_status(path, error);
	if (error || status.type() == std::filesystem::file_type::not_found) {
		return false;
	}

	mode = 0;
	switch (status.type()) {
	case std::filesystem::file_type::regular:
		mode |= S_IFREG;
		break;
	case std::filesystem::file_type::directory:
		mode |= S_IFDIR;
		break;
	case std::filesystem::file_type::symlink:
#ifdef S_IFLNK
		mode |= S_IFLNK;
#elif defined(_S_IFLNK)
		mode |= _S_IFLNK;
#endif
		break;
	default:
		break;
	}

	const auto permissions = status.permissions();
	if (permissions != std::filesystem::perms::unknown) {
		const auto add_permission = [&mode, permissions](
		std::filesystem::perms permission, mode_t bit) {
			if ((permissions & permission) != std::filesystem::perms::none) {
				mode |= bit;
			}
		};
		add_permission(std::filesystem::perms::owner_read, S_IRUSR);
		add_permission(std::filesystem::perms::owner_write, S_IWUSR);
		add_permission(std::filesystem::perms::owner_exec, S_IXUSR);
		add_permission(std::filesystem::perms::group_read, S_IRGRP);
		add_permission(std::filesystem::perms::group_write, S_IWGRP);
		add_permission(std::filesystem::perms::group_exec, S_IXGRP);
		add_permission(std::filesystem::perms::others_read, S_IROTH);
		add_permission(std::filesystem::perms::others_write, S_IWOTH);
		add_permission(std::filesystem::perms::others_exec, S_IXOTH);
	}

	uid = 0;
	gid = 0;
	size = 0;
	if (status.type() == std::filesystem::file_type::regular ||
		status.type() == std::filesystem::file_type::symlink) {
		size = std::filesystem::file_size(path, error);
		if (error) {
			size = 0;
		}
	}
	return true;
#endif
}

} // namespace

FileBrowserFormAction::FileBrowserFormAction(View& vv,
	std::string formstr,
	ConfigContainer* cfg,
	Variant variant)
	: FormAction(vv, formstr, cfg)
	, variant(variant)
	, current_directory(f, "current_directory")
	, file_prompt_line(f, "fileprompt")
	, filename_input(f, "filename")
	, files_list("files", FormAction::f, cfg->get_configvalue_as_int("scrolloff"))
	, view(vv)
{
}

bool FileBrowserFormAction::handle_event(const Event& event)
{
	const std::string focus = f.get_focus();
	if (focus == "filename") {
		return filename_input.handle_event(event);
	}
	return false;
}

bool FileBrowserFormAction::process_operation(Operation op,
	const std::vector<std::string>& /* args */,
	BindingType /*bindingType*/)
{
	switch (op) {
	case OP_OPEN: {
		/*
		 * whenever "ENTER" is hit, we need to distinguish two different cases:
		 *   - focus on files list => in case of directory, enter directory.
		 *     Otherwise, overwrite filename field with name of entry
		 *   - focus on filename field => exit dialog and return filename
		 */
		LOG(Level::DEBUG_, "FileBrowserFormAction: 'opening' item");
		const std::string focus = f.get_focus();
		if (focus.length() > 0) {
			if (focus == "files") {
				const auto selected_position = files_list.get_position();
				const auto selection = id_at_position[selected_position];
				switch (selection.filetype) {
				case file_system::FileType::Directory: {
					const int status = change_directory(selection.name);
					LOG(Level::DEBUG_,
						"FileBrowserFormAction:OP_OPEN: chdir(%s) = %i",
						selection.name,
						status);
					files_list.set_position(0);
					auto fn = utils::getcwd();
					update_title(fn);

					do_redraw = true;
				}
				break;
				case file_system::FileType::RegularFile: {
					filename_input.set_value(selection.name.display());
					f.set_focus("filename");
				}
				break;
				default:
					// TODO: show error message
					break;
				}
			} else {
				const std::string filename = filename_input.get_value();
				if (variant == Variant::DirectorySelection) {
					auto fn = utils::getcwd();
					if (!filename.empty()) {
						fn.push(Filepath::from_utf8_string(filename));
					}
					result = fn;
				} else {
					if (!filename.empty()) {
						auto fn = utils::getcwd();
						fn.push(Filepath::from_utf8_string(filename));
						/*
						 * this check is very important, as people will
						 * kill us if they accidentaly overwrote their
						 * files with no further warning...
						 */
						std::error_code filesystem_error;
						const bool file_exists = std::filesystem::exists(
								fn.to_locale_string(), filesystem_error);
						if (file_exists && !filesystem_error) {
							f.set_focus("files");
							if (v.confirm(
									strprintf::fmt(
										_("Do you really want to overwrite `%s' "
											"(y:Yes n:No)? "),
										fn),
									_("yn")) == *_("y")) {
								result = fn;
							}
							f.set_focus("filename");
						} else {
							result = fn;
						}
					}
				}
				if (result.has_value()) {
					curs_set(0);
					v.pop_current_formaction();
				}
			}
		}
	}
	break;
	case OP_SWITCH_FOCUS: {
		LOG(Level::DEBUG_, "view::filebrowser: focusing different widget");
		const std::string focus = f.get_focus();
		if (focus == "files") {
			f.set_focus("filename");
		} else {
			f.set_focus("files");
		}
		break;
	}
	case OP_PREV:
	case OP_SK_UP:
		if (f.get_focus() == "files") {
			files_list.move_up(cfg->get_configvalue_as_bool("wrap-scroll"));
		} else {
			f.set_focus("files");
		}
		break;
	case OP_NEXT:
	case OP_SK_DOWN:
		if (f.get_focus() == "files") {
			if (!files_list.move_down(
					cfg->get_configvalue_as_bool("wrap-scroll"))) {
				f.set_focus("filename");
			}
		}
		break;
	case OP_SK_HOME:
		if (f.get_focus() == "files") {
			files_list.move_to_first();
		}
		break;
	case OP_SK_END:
		if (f.get_focus() == "files") {
			files_list.move_to_last();
		}
		break;
	case OP_SK_PGUP:
		if (f.get_focus() == "files") {
			files_list.move_page_up(
				cfg->get_configvalue_as_bool("wrap-scroll"));
		}
		break;
	case OP_SK_PGDOWN:
		if (f.get_focus() == "files") {
			files_list.move_page_down(
				cfg->get_configvalue_as_bool("wrap-scroll"));
		}
		break;
	case OP_SK_HALF_PAGE_UP:
		if (f.get_focus() == "files") {
			files_list.scroll_halfpage_up(cfg->get_configvalue_as_bool("wrap-scroll"));
		}
		break;
	case OP_SK_HALF_PAGE_DOWN:
		if (f.get_focus() == "files") {
			files_list.scroll_halfpage_down(cfg->get_configvalue_as_bool("wrap-scroll"));
		}
		break;
	case OP_QUIT:
		LOG(Level::DEBUG_, "view::filebrowser: quitting");
		curs_set(0);
		v.pop_current_formaction();
		filename_input.set_value("");
		break;
	case OP_HARDQUIT:
		LOG(Level::DEBUG_, "view::filebrowser: hard quitting");
		while (v.formaction_stack_size() > 0) {
			v.pop_current_formaction();
		}
		filename_input.set_value("");
		break;
	default:
		report_unhandled_operation(op);
		return false;
	}
	return true;
}

void FileBrowserFormAction::update_title(const Filepath& working_directory)
{
	const unsigned int width = files_list.get_width();

	FmtStrFormatter fmt;
	fmt.register_fmt('N', PROGRAM_NAME);
	fmt.register_fmt('V', utils::program_version());
	fmt.register_fmt('f', working_directory.display());

	std::string title{};
	switch (variant) {
	case Variant::FileSelection:
		title = cfg->get_configvalue("filebrowser-title-format");
		break;
	case Variant::DirectorySelection:
		title = cfg->get_configvalue("dirbrowser-title-format");
		break;
	}
	set_title(fmt.do_format(title, width));
}

std::vector<Filepath> get_sorted_filelist()
{
	std::vector<Filepath> ret;
	const auto cwd = std::filesystem::path(utils::getcwd().to_locale_string());
	std::error_code error;
	for (std::filesystem::directory_iterator it(cwd, error), end;
		!error && it != end;
		it.increment(error)) {
		const auto name = it->path().filename().string();
		if (name != "." && name != "..") {
			ret.push_back(Filepath::from_locale_string(name));
		}
	}

	std::sort(ret.begin(), ret.end());

	if (utils::getcwd() != "/"_path) {
		ret.emplace(ret.begin(), ".."_path);
	}

	return ret;
}

std::vector<Filepath> get_sorted_dirlist()
{
	std::vector<Filepath> ret;
	const auto cwd = std::filesystem::path(utils::getcwd().to_locale_string());
	std::error_code error;
	for (std::filesystem::directory_iterator it(cwd, error), end;
		!error && it != end;
		it.increment(error)) {
		const auto name = it->path().filename().string();
		if (name == "." || name == "..") {
			continue;
		}
		auto status = it->symlink_status(error);
		if (!error && std::filesystem::is_directory(status)) {
			ret.push_back(Filepath::from_locale_string(name));
		}
		if (error) {
			error.clear();
		}
	}

	std::sort(ret.begin(), ret.end());

	if (utils::getcwd() != "/"_path) {
		ret.emplace(ret.begin(), ".."_path);
	}

	return ret;
}

void FileBrowserFormAction::prepare()
{
	/*
	 * prepare is always called before an operation is processed,
	 * and if a redraw is necessary, it updates the list of files
	 * in the current directory.
	 */
	if (do_redraw) {
		update_title(utils::getcwd());
		current_directory.set_text(strprintf::fmt("(%s) ", utils::getcwd().to_locale_string()));

		id_at_position.clear();
		lines.clear();
		switch (variant) {
		case Variant::FileSelection:
			for (auto filename : get_sorted_filelist()) {
				add_file(id_at_position, filename);
			}
			break;
		case Variant::DirectorySelection:
			for (auto directory : get_sorted_dirlist()) {
				add_file(id_at_position, directory);
			}
			break;
		}

		auto render_line = [this](std::uint32_t line, std::uint32_t width) -> StflRichText {
			(void)width;
			return lines[line];
		};

		files_list.invalidate_list_content(lines.size(), render_line);
		do_redraw = false;
	}

	std::string focus = f.get_focus();
	if (focus == "files") {
		curs_set(0);
	} else {
		curs_set(1);
	}
}

void FileBrowserFormAction::init()
{
	// In filebrowser, keyboard focus is at the input field, so user will be
	// unable to use alphanumeric keys to confirm or quit the dialog (e.g. they
	// can't quit with the default `q` bind).
	KeyMap* keys = view.get_keymap();
	keys->set_key(OP_OPEN, KeyCombination("ENTER"), id());
	keys->set_key(OP_QUIT, KeyCombination("ESC"), id());
	view.set_keymap(keys);

	set_keymap_hints();

	switch (variant) {
	case Variant::FileSelection:
		file_prompt_line.set_text(_("Filename: "));
		break;
	case Variant::DirectorySelection:
		file_prompt_line.set_text(_("Directory: "));
		break;
	}

	const auto save_path = cfg->get_configvalue_as_filepath("save-path");

	LOG(Level::DEBUG_, "view::filebrowser: save-path is '%s'", save_path);

	const int status = change_directory(save_path);
	LOG(Level::DEBUG_, "view::filebrowser: chdir(%s) = %i", save_path, status);

	std::string filenametext;
	if (variant == Variant::FileSelection) {
		filenametext = default_filename.display();
	}

	filename_input.set_value(filenametext);

	// Set position to 0 and back to ensure that the text is visible
	draw_form();
	// TODO: #2326 use length by graphemes
	// See: https://github.com/newsboat/newsboat/pull/2561#discussion_r1357376071
	filename_input.set_position(filenametext.length());
}

std::vector<KeyMapHintEntry> FileBrowserFormAction::get_keymap_hint() const
{
	static const std::vector<KeyMapHintEntry> hints = {
		{OP_QUIT, _("Cancel")},
		{OP_OPEN, _("Save")},
		{OP_SWITCH_FOCUS, _("Switch focus")},
	};
	return hints;
}

void FileBrowserFormAction::add_file(
	std::vector<file_system::FileSystemEntry>& id_at_position,
	const Filepath& filename)
{
	mode_t mode;
	file_system::UserId uid;
	file_system::GroupId gid;
	std::uintmax_t size;
	if (get_file_metadata(filename, mode, uid, gid, size)) {
		const auto ftype = file_system::mode_to_filetype(mode);

		const auto rwxbits = file_system::permissions_string(mode);
		const auto owner = file_system::get_user_padded(uid);
		const auto group = file_system::get_group_padded(gid);
		std::string formattedfilename = get_formatted_filename(filename, mode);

		std::string sizestr = strprintf::fmt(
				"%12" PRIi64,
				// File sizes in the file browser are displayed as signed 64-bit
				// integers on all supported platforms.
				static_cast<int64_t>(size));
		std::string line = strprintf::fmt("%c%s %s %s %s %s",
				file_system::filetype_to_char(ftype),
				rwxbits,
				owner,
				group,
				sizestr,
				formattedfilename);
		lines.push_back(StflRichText::from_plaintext(line));
		id_at_position.push_back(file_system::FileSystemEntry{ftype, filename});
	}
}

std::string FileBrowserFormAction::get_formatted_filename(const Filepath& filename,
	mode_t mode)
{
	const auto filename_str = filename.display();
	const auto suffix = file_system::mode_suffix(mode);
	if (suffix.has_value()) {
		return strprintf::fmt("%s%c", filename_str, suffix.value());
	} else {
		return filename_str;
	}
}

std::string FileBrowserFormAction::title()
{
	switch (variant) {
	case Variant::FileSelection:
		return strprintf::fmt(_("Save File - %s"), utils::getcwd());
		break;
	case Variant::DirectorySelection:
		return strprintf::fmt(_("Save Files - %s"), utils::getcwd());
		break;
	}
	return "";
}

} // namespace newsboat
