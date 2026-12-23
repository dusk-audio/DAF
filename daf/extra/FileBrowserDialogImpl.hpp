/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2024 Filipe Coelho <falktx@falktx.com>
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with
 * or without fee is hereby granted, provided that the above copyright notice and this
 * permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD
 * TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN
 * NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#if !defined(DAF_FILE_BROWSER_DIALOG_HPP_INCLUDED) && !defined(DGL_FILE_BROWSER_DIALOG_HPP_INCLUDED)
# error bad include
#endif

#if !defined(DGL_USE_FILE_BROWSER) && defined(DAF_UI_FILE_BROWSER) && DAF_UI_FILE_BROWSER == 0
# error To use File Browser in DAF plugins please set DAF_UI_FILE_BROWSER to 1
#endif

// --------------------------------------------------------------------------------------------------------------------
// File Browser Dialog stuff

struct FileBrowserData;
typedef FileBrowserData* FileBrowserHandle;

// --------------------------------------------------------------------------------------------------------------------

/**
  File browser options, for customizing the file browser dialog.@n
  By default the file browser dialog will be work as "open file" in the current working directory.
*/
struct FileBrowserOptions {
    /** Whether we are saving, opening files otherwise (default) */
    bool saving;

    /** Suggested filename when saving, required in some platforms (basename without path separators) */
    const char* defaultName;

    /** Start directory, uses current working directory if null */
    const char* startDir;

    /** File browser dialog window title, uses "FileBrowser" if null */
    const char* title;

    /** Class name of the matching Application instance that controls this dialog */
    const char* className;

   /**
      A kind of file that the user can choose.
    */
    struct Filter {
      /** Text for the user, such as "Audio files" */
      const char* label;
      /** File name patterns separated by semicolons, such as "*.wav;*.aif?". Upper and lower case are the same. */
      const char* patterns;
    };

    /** The filters that the user can choose from, or null for every file. They only need to exist during the call. */
    const Filter* filters;
    uint numFilters;

    /** Index of the filter to start with */
    uint initialFilter;

    /** Whether the user can choose several files or folders, when opening */
    bool multiple;

    /** Whether the user chooses folders instead of files, when opening */
    bool folders;

    /** Handle of the parent window for xdg-desktop-portal, see Window::getPortalParentHandle(), or null for the
        window that opens the dialog */
    const char* parentHandle;

   /**
      File browser button state.
      This allows to customize the behaviour of the file browse dialog buttons.
      Note these are merely hints, not all systems support them.
    */
    enum ButtonState {
      kButtonInvisible,
      kButtonVisibleUnchecked,
      kButtonVisibleChecked,
    };

   /**
      File browser buttons.
    */
    struct Buttons {
      /** Whether to list all files vs only those with matching file extension */
      ButtonState listAllFiles;
      /** Whether to show hidden files */
      ButtonState showHidden;
      /** Whether to show list of places (bookmarks) */
      ButtonState showPlaces;

      /** Constructor for default values */
      Buttons()
            : listAllFiles(kButtonVisibleUnchecked),
              showHidden(kButtonVisibleUnchecked),
              showPlaces(kButtonVisibleChecked) {}
    } buttons;

    /** Constructor for default values */
    FileBrowserOptions()
      : saving(false),
        defaultName(nullptr),
        startDir(nullptr),
        title(nullptr),
        className(nullptr),
        filters(nullptr),
        numFilters(0),
        initialFilter(0),
        multiple(false),
        folders(false),
        parentHandle(nullptr),
        buttons() {}
};

/**
  What the user chose in a file browser dialog.@n
  It is valid until the dialog is closed, or during the call that it is passed to.
*/
struct FileBrowserResult {
    /** Full UTF-8 paths, none if the user cancelled */
    const char* const* paths;
    uint numPaths;

    /** Index of the filter that goes with the choice, or -1 if there are no filters */
    int filter;
};

// --------------------------------------------------------------------------------------------------------------------

/**
  Create a new file browser dialog.

  @p isEmbed:     Whether the window this dialog belongs to is an embed/child window (needed to close dialog on Windows)
  @p windowId:    The native window id to attach this dialog to as transient parent (X11 Window, HWND or NSView*)
  @p scaleFactor: Scale factor to use (only used on X11)
  @p options:     Extra options, optional
  By default the file browser dialog will work as "open file" in the current working directory.

  Returns null if the system cannot show a dialog for these options, so that the caller can offer something else.
  Without a portal, the X11 dialog opens a single file and nothing more.

  When saving, a name that fits none of the filters gets the extension of the chosen filter's first pattern. A filter
  for all files only counts if the user picks it. If the user picks another filter, the extension of the one before is
  replaced. On Windows, a name that only fits another filter gets the extension as well. On macOS, the dialog asks about
  a name that only fits a pattern such as "*.aif?". In a sandbox, the name stays as the portal returns it.
  The dialog asks before the user replaces a file.
*/
FileBrowserHandle fileBrowserCreate(bool isEmbed,
                                    uintptr_t windowId,
                                    double scaleFactor,
                                    const FileBrowserOptions& options = FileBrowserOptions());

#ifdef DGL_RUNTIME_BACKEND
/**
  Create a new file browser dialog, for a window of a DGL_BACKEND=both build.

  @p isX11 says whether @p windowId is an X11 window rather than a Wayland one; the call above assumes X11.
  A Wayland window gets the xdg-desktop-portal dialog or none, as in a Wayland-only build, and no X11
  connection is opened for it.
*/
FileBrowserHandle fileBrowserCreate(bool isEmbed,
                                    uintptr_t windowId,
                                    double scaleFactor,
                                    const FileBrowserOptions& options,
                                    bool isX11);
#endif

/**
  Idle the file browser dialog handle.@n
  Returns true if dialog was closed (with or without a file selection),
  in which case this idle function must not be called anymore for this handle.
  You can then call fileBrowserGetPath to know the selected file (or null if cancelled).
*/
bool fileBrowserIdle(FileBrowserHandle handle);

/**
  Close and free the file browser dialog, handle must not be used afterwards.
*/
void fileBrowserClose(FileBrowserHandle handle);

/**
  Get the path chosen by the user or null.@n
  Should only be called after fileBrowserIdle returns true.
*/
const char* fileBrowserGetPath(FileBrowserHandle handle);

/**
  Get every path chosen by the user, and the filter.@n
  Should only be called after fileBrowserIdle returns true.
*/
FileBrowserResult fileBrowserGetResult(FileBrowserHandle handle);

// --------------------------------------------------------------------------------------------------------------------
