//*********************************************************
//
//    Copyright (c) Microsoft. All rights reserved.
//    This code is licensed under the MIT License.
//    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF
//    ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
//    TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
//    PARTICULAR PURPOSE AND NONINFRINGEMENT.
//
//*********************************************************
//! @file
//! Helpers for interfacing with the Windows filesystem APIs.
#ifndef __WIL_FILESYSTEM_INCLUDED
#define __WIL_FILESYSTEM_INCLUDED

#ifdef _KERNEL_MODE
#error This header is not supported in kernel-mode.
#endif

#include <new>
#include <combaseapi.h> // Needed for CoTaskMemFree() used in output of some helpers.
#include <winbase.h>    // LocalAlloc
#include <PathCch.h>
#include "wistd_type_traits.h"
#include "result.h"
#include "win32_helpers.h"
#include "resource.h"

#if WIL_USE_STL
#include <iterator>
#endif

namespace wil
{
//! Determines if a path is an extended length path that can be used to access paths longer than MAX_PATH.
//! @param path The path to inspect.
//! @return `true` if `path` begins with the `\\?\` extended-length prefix; otherwise `false`.
inline bool is_extended_length_path(_In_ PCWSTR path)
{
    return wcsncmp(path, L"\\\\?\\", 4) == 0;
}

#if (_WIN32_WINNT >= _WIN32_WINNT_WIN7)
//! Finds the last segment of a path.
//! Returns a pointer just past the last backslash in `path`, ignoring a single trailing backslash (which is kept as part of the
//! returned segment), so `C:\dir\file` yields `file` while `C:\dir\sub\` yields `sub\`. If `path` has no backslash (apart from a
//! possible trailing one), for example `file` or `file\`, the result points to its null terminator.
//! @param path The path to inspect.
//! @return A pointer within `path` to the start of its final segment (or its null terminator, as described above).
//! @note Only backslashes are recognized as path separators; forward slashes and the drive-letter colon are not, so a
//! drive-relative path such as `C:file` yields a pointer to the null terminator rather than to `file`.
inline PCWSTR find_last_path_segment(_In_ PCWSTR path)
{
    auto const pathLength = wcslen(path);
    // If there is a trailing slash ignore that in the search.
    auto const limitedLength = ((pathLength > 0) && (path[pathLength - 1] == L'\\')) ? (pathLength - 1) : pathLength;

    PCWSTR result = nullptr;
    auto const offset = FindStringOrdinal(FIND_FROMEND, path, static_cast<int>(limitedLength), L"\\", 1, TRUE);
    if (offset == -1)
    {
        result = path + pathLength; // null terminator
    }
    else
    {
        result = path + offset + 1; // just past the slash
    }
    return result;
}
#endif

//! Determines if the file name is one of the special "." or ".." names.
//! @param fileName The file name to test.
//! @return `true` if `fileName` is exactly `.` or `..`; otherwise `false`.
inline bool path_is_dot_or_dotdot(_In_ PCWSTR fileName)
{
    return ((fileName[0] == L'.') && ((fileName[1] == L'\0') || ((fileName[1] == L'.') && (fileName[2] == L'\0'))));
}

//! Extracts the zero-based drive number from a path, if it has one.
//! On success `driveNumber` receives the zero-based drive index, where `0` is `A:`, `1` is `B:`, and so on.
//! @param path The path to inspect.
//! @param driveNumber Receives the zero-based drive number, or `-1` when `path` has no drive letter.
//! @return `true` if `path` has a drive letter; otherwise `false`.
//! @note Supports both regular and `\\?\` extended-length paths.
inline bool try_get_drive_letter_number(_In_ PCWSTR path, _Out_ int* driveNumber)
{
    if (path[0] == L'\\' && path[1] == L'\\' && path[2] == L'?' && path[3] == L'\\')
    {
        path += 4;
    }
    if (path[0] && (path[1] == L':'))
    {
        if ((path[0] >= L'a') && (path[0] <= L'z'))
        {
            *driveNumber = path[0] - L'a';
            return true;
        }
        else if ((path[0] >= L'A') && (path[0] <= L'Z'))
        {
            *driveNumber = path[0] - L'A';
            return true;
        }
    }
    *driveNumber = -1;
    return false;
}

#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP) && (_WIN32_WINNT >= _WIN32_WINNT_WIN7)

// PathCch.h APIs are only in desktop API for now.

//! Computes the length of the leading portion of `path` that is its parent directory.
//! The parent directory is the prefix of `path`, from its start up to (but not including) the final segment, so it includes the
//! separating backslash. A single trailing backslash is ignored, so both `C:\foo\bar` and `C:\foo\bar\` yield `C:\foo\`, while a
//! single segment such as `C:\foo` yields the root `C:\`. A parent is reported only for a rooted path (drive-letter, UNC, or
//! root-relative); the function returns `false` and sets the length to 0 for a bare root such as `C:\`, and likewise for any
//! relative path such as `foo\bar` (even though `foo` is its parent).
//! @param path The path to inspect.
//! @param parentPathLength Receives the length, in characters, of the parent-directory prefix (which begins at `path`) or 0 when
//! there is no parent.
//! @return `true` if `path` is a rooted path that has a parent directory; otherwise `false` (a bare root, or a relative path).
inline bool try_get_parent_path_range(_In_ PCWSTR path, _Out_ size_t* parentPathLength)
{
    *parentPathLength = 0;
    bool hasParent = false;
    PCWSTR rootEnd = nullptr;
    if (SUCCEEDED(PathCchSkipRoot(path, &rootEnd)) && (*rootEnd != L'\0'))
    {
        auto const lastSegment = find_last_path_segment(path);
        *parentPathLength = lastSegment - path;
        hasParent = (*parentPathLength != 0);
    }
    return hasParent;
}

//! Creates the specified directory along with any missing parent directories, as needed.
//! @param path The directory to create; missing intermediate directories are created as well.
//! @param securityAttributes Optional security attributes applied to every directory this call creates. Directories that
//! already exist are not changed.
//! @return `S_OK` on success (including when the directory already exists), or a failure `HRESULT` from an underlying call to
//! `CreateDirectoryW`.
inline HRESULT CreateDirectoryDeepNoThrow(PCWSTR path, _In_opt_ LPSECURITY_ATTRIBUTES securityAttributes = nullptr) WI_NOEXCEPT
{
    if (::CreateDirectoryW(path, securityAttributes))
    {
        return S_OK;
    }

    auto err = ::GetLastError();
    if (err == ERROR_PATH_NOT_FOUND)
    {
        size_t parentLength{};
        if (try_get_parent_path_range(path, &parentLength))
        {
            wistd::unique_ptr<wchar_t[]> parent(new (std::nothrow) wchar_t[parentLength + 1]);
            RETURN_IF_NULL_ALLOC(parent.get());
            RETURN_IF_FAILED(StringCchCopyNW(parent.get(), parentLength + 1, path, parentLength));
            RETURN_IF_FAILED(CreateDirectoryDeepNoThrow(parent.get(), securityAttributes)); // recurs
            if (::CreateDirectoryW(path, securityAttributes))
            {
                return S_OK;
            }

            err = ::GetLastError();
        }
    }

    if (err != ERROR_ALREADY_EXISTS)
    {
        RETURN_WIN32(err);
    }

    DWORD attributes = ::GetFileAttributesW(path);
    if ((attributes == INVALID_FILE_ATTRIBUTES) || !WI_IsFlagSet(attributes, FILE_ATTRIBUTE_DIRECTORY))
    {
        RETURN_WIN32(err);
    }

    return S_OK;
}

#ifdef WIL_ENABLE_EXCEPTIONS
//! Creates a directory along with any missing parent directories, throwing on failure.
//! The exception-based counterpart to @ref CreateDirectoryDeepNoThrow; see that function for details.
//! @param path The directory to create, together with any missing intermediate directories.
//! @param securityAttributes Optional security attributes applied to every directory this call creates.
inline void CreateDirectoryDeep(PCWSTR path, _In_opt_ LPSECURITY_ATTRIBUTES securityAttributes = nullptr)
{
    THROW_IF_FAILED(CreateDirectoryDeepNoThrow(path, securityAttributes));
}
#endif // WIL_ENABLE_EXCEPTIONS

//! A strongly typed version of the Win32 API `GetFullPathNameW`.
//! Returns the path in an allocated buffer so it can handle long paths, and optionally returns a pointer to the file-name part.
//! @tparam string_type The string type that receives the result.
//! @tparam stackBufferLength Size, in characters, of the initial on-stack buffer; a larger buffer is heap-allocated if needed.
//! @param file The path to expand to a fully qualified form.
//! @param path Receives the fully qualified path.
//! @param filePart Optional. If non-null, receives a pointer, within `path`, to the start of the file-name component.
//! @return `S_OK` on success, otherwise a failure `HRESULT`
template <typename string_type, size_t stackBufferLength = 256>
HRESULT GetFullPathNameW(PCWSTR file, string_type& path, _Outptr_opt_ PCWSTR* filePart = nullptr)
{
    wil::assign_null_to_opt_param(filePart);
    const auto hr = AdaptFixedSizeToAllocatedResult<string_type, stackBufferLength>(
        path, [&](_Out_writes_(valueLength) PWSTR value, size_t valueLength, _Out_ size_t* valueLengthNeededWithNull) -> HRESULT {
            // Note that GetFullPathNameW() is not limited to MAX_PATH
            // but it does take a fixed size buffer.
            *valueLengthNeededWithNull = ::GetFullPathNameW(file, static_cast<DWORD>(valueLength), value, nullptr);
            RETURN_LAST_ERROR_IF(*valueLengthNeededWithNull == 0);
            WI_ASSERT((*value != L'\0') == (*valueLengthNeededWithNull < valueLength));
            if (*valueLengthNeededWithNull < valueLength)
            {
                (*valueLengthNeededWithNull)++; // it fit, account for the null
            }
            return S_OK;
        });
    if (SUCCEEDED(hr) && filePart)
    {
        *filePart = wil::find_last_path_segment(details::string_maker<string_type>::get(path));
    }
    return hr;
}

#ifdef WIL_ENABLE_EXCEPTIONS
//! A strongly typed version of the Win32 API `GetFullPathNameW` that returns the fully qualified path, throwing on failure.
//! The exception-based counterpart to @ref wil::GetFullPathNameW(PCWSTR,string_type&,PCWSTR*) "the non-throwing overload"; see
//! that overload for details.
template <typename string_type = wil::unique_cotaskmem_string, size_t stackBufferLength = 256>
string_type GetFullPathNameW(PCWSTR file, _Outptr_opt_ PCWSTR* filePart = nullptr)
{
    string_type result{};
    THROW_IF_FAILED((GetFullPathNameW<string_type, stackBufferLength>(file, result, filePart)));
    return result;
}
#endif

//! Options controlling @ref wil::RemoveDirectoryRecursiveNoThrow and @ref wil::RemoveDirectoryRecursive.
enum class RemoveDirectoryOptions
{
    None = 0,                //!< Recursively delete the directory and all of its contents (the default).
    KeepRootDirectory = 0x1, //!< Delete the directory's contents but leave the (now empty) root directory in place.
    RemoveReadOnly = 0x2,    //!< Clear read-only attribute on files that may otherwise block deletion
};
DEFINE_ENUM_FLAG_OPERATORS(RemoveDirectoryOptions);

/// @cond
namespace details
{
    // Reparse points should not be traversed in most recursive walks of the file system,
    // unless allowed through the appropriate reparse tag.
    inline bool CanRecurseIntoDirectory(const FILE_ATTRIBUTE_TAG_INFO& info)
    {
        return (
            WI_IsFlagSet(info.FileAttributes, FILE_ATTRIBUTE_DIRECTORY) &&
            (WI_IsFlagClear(info.FileAttributes, FILE_ATTRIBUTE_REPARSE_POINT) ||
             (IsReparseTagDirectory(info.ReparseTag) || (info.ReparseTag == IO_REPARSE_TAG_WCI))));
    }
} // namespace details
/// @endcond

//! Returns a handle to a directory only when it is safe to recurse into it during a recursive walk or delete.
//! Recursion is safe only when `path` names a real directory that is not a name surrogate (symbolic link, mount point) and whose
//! reparse tag, if any, permits traversal; otherwise an empty handle is returned. Primarily an implementation detail of
//! @ref RemoveDirectoryRecursiveNoThrow.
inline wil::unique_hfile TryCreateFileCanRecurseIntoDirectory(
    PCWSTR path, PWIN32_FIND_DATAW fileFindData, DWORD access = GENERIC_READ | /*DELETE*/ 0x00010000L, DWORD share = FILE_SHARE_READ)
{
    wil::unique_hfile result(
        CreateFileW(path, access, share, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (result)
    {
        FILE_ATTRIBUTE_TAG_INFO fati{};
        if (GetFileInformationByHandleEx(result.get(), FileAttributeTagInfo, &fati, sizeof(fati)) &&
            details::CanRecurseIntoDirectory(fati))
        {
            if (fileFindData)
            {
                // Refresh the found file's data now that we have secured the directory from external manipulation.
                fileFindData->dwFileAttributes = fati.FileAttributes;
                fileFindData->dwReserved0 = fati.ReparseTag;
            }
        }
        else
        {
            result.reset();
        }
    }

    return result;
}

//! Recursively deletes a directory and everything beneath it.
//! Deletes every file and subdirectory under `inputPath`, then `inputPath` itself unless
//! @ref RemoveDirectoryOptions::KeepRootDirectory is specified. Directory reparse points (symbolic links, mount points) are
//! deleted without being traversed, so the operation stays within the target tree. Child paths are converted to extended-length
//! `\\?\` form for you, so deep or long descendants are handled automatically. Pass `inputPath` itself in extended-length form
//! when it may exceed `MAX_PATH` characters or is a non-normalized name.
//! @param inputPath The root directory to delete.
//! @param options Flags controlling the delete.
//! @param deleteHandle Optional handle to `inputPath`, already opened with delete access. When supplied, `inputPath` is removed
//! through this handle instead of by its path, which closes a time-of-check/time-of-use (TOCTOU) window. Used primarily by this
//! function's internal recursion.
//! @return `S_OK` on success, or a failure `HRESULT`
inline HRESULT RemoveDirectoryRecursiveNoThrow(
    PCWSTR inputPath, RemoveDirectoryOptions options = RemoveDirectoryOptions::None, HANDLE deleteHandle = INVALID_HANDLE_VALUE) WI_NOEXCEPT
{
    wil::unique_hlocal_string path;
    PATHCCH_OPTIONS combineOptions = PATHCCH_NONE;

    if (is_extended_length_path(inputPath))
    {
        path = wil::make_hlocal_string_nothrow(inputPath);
        RETURN_IF_NULL_ALLOC(path);
        // PathAllocCombine will convert extended length paths to regular paths if shorter than
        // MAX_PATH, avoid that behavior to provide access inputPath with non-normalized names.
        combineOptions = PATHCCH_ENSURE_IS_EXTENDED_LENGTH_PATH;
    }
    else
    {
        // For regular paths normalize here to get consistent results when searching and deleting.
        RETURN_IF_FAILED(wil::GetFullPathNameW(inputPath, path));
        combineOptions = PATHCCH_ALLOW_LONG_PATHS;
    }

    wil::unique_hlocal_string searchPath;
    RETURN_IF_FAILED(::PathAllocCombine(path.get(), L"*", combineOptions, &searchPath));

    WIN32_FIND_DATAW fd{};
    wil::unique_hfind findHandle(::FindFirstFileW(searchPath.get(), &fd));
    RETURN_LAST_ERROR_IF(!findHandle);

    for (;;)
    {
        // skip "." and ".."
        if (!(WI_IsFlagSet(fd.dwFileAttributes, FILE_ATTRIBUTE_DIRECTORY) && path_is_dot_or_dotdot(fd.cFileName)))
        {
            // Need to form an extended length path to provide the ability to delete paths > MAX_PATH
            // and files with non-normalized names (dots or spaces at the end).
            wil::unique_hlocal_string pathToDelete;
            RETURN_IF_FAILED(::PathAllocCombine(
                path.get(), fd.cFileName, PATHCCH_ENSURE_IS_EXTENDED_LENGTH_PATH | PATHCCH_DO_NOT_NORMALIZE_SEGMENTS, &pathToDelete));
            if (WI_IsFlagSet(fd.dwFileAttributes, FILE_ATTRIBUTE_DIRECTORY))
            {
                // Get a handle to the directory to delete, preventing it from being replaced to prevent writes which could be
                // used to bypass permission checks, and verify that it is not a name surrogate (e.g. symlink, mount point, etc).
                wil::unique_hfile recursivelyDeletableDirectoryHandle = TryCreateFileCanRecurseIntoDirectory(pathToDelete.get(), &fd);
                if (recursivelyDeletableDirectoryHandle)
                {
                    RemoveDirectoryOptions localOptions = options;
                    RETURN_IF_FAILED(RemoveDirectoryRecursiveNoThrow(
                        pathToDelete.get(),
                        WI_ClearFlag(localOptions, RemoveDirectoryOptions::KeepRootDirectory),
                        recursivelyDeletableDirectoryHandle.get()));
                }
                else if (WI_IsFlagSet(fd.dwFileAttributes, FILE_ATTRIBUTE_REPARSE_POINT))
                {
                    // This is a directory reparse point that should not be recursed. Delete it without traversing into it.
                    RETURN_IF_WIN32_BOOL_FALSE(::RemoveDirectoryW(pathToDelete.get()));
                }
                else
                {
                    // Failed to grab a handle to the file or to read its attributes. This is not safe to recurse.
                    RETURN_WIN32(::GetLastError());
                }
            }
            else
            {
                // Try a DeleteFile.  Some errors may be recoverable.
                if (!::DeleteFileW(pathToDelete.get()))
                {
                    // Fail for anything other than ERROR_ACCESS_DENIED with option to RemoveReadOnly available
                    bool potentiallyFixableReadOnlyProblem =
                        WI_IsFlagSet(options, RemoveDirectoryOptions::RemoveReadOnly) && ::GetLastError() == ERROR_ACCESS_DENIED;
                    RETURN_LAST_ERROR_IF(!potentiallyFixableReadOnlyProblem);

                    // Fail if the file does not have read-only set, likely just an ACL problem
                    DWORD fileAttr = ::GetFileAttributesW(pathToDelete.get());
                    RETURN_LAST_ERROR_IF(!WI_IsFlagSet(fileAttr, FILE_ATTRIBUTE_READONLY));

                    // Remove read-only flag, setting to NORMAL if completely empty
                    WI_ClearFlag(fileAttr, FILE_ATTRIBUTE_READONLY);
                    if (fileAttr == 0)
                    {
                        fileAttr = FILE_ATTRIBUTE_NORMAL;
                    }

                    // Set the new attributes and try to delete the file again, returning any failure
                    ::SetFileAttributesW(pathToDelete.get(), fileAttr);
                    RETURN_IF_WIN32_BOOL_FALSE(::DeleteFileW(pathToDelete.get()));
                }
            }
        }

        if (!::FindNextFileW(findHandle.get(), &fd))
        {
            auto const err = ::GetLastError();
            if (err == ERROR_NO_MORE_FILES)
            {
                break;
            }
            RETURN_WIN32(err);
        }
    }

    if (WI_IsFlagClear(options, RemoveDirectoryOptions::KeepRootDirectory))
    {
        if (deleteHandle != INVALID_HANDLE_VALUE)
        {
#if (NTDDI_VERSION >= NTDDI_WIN10_RS1)
            // DeleteFile and RemoveDirectory use POSIX delete, falling back to non-POSIX on most errors. Do the same here.
            FILE_DISPOSITION_INFO_EX fileInfoEx{};
            fileInfoEx.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS;
            if (!SetFileInformationByHandle(deleteHandle, FileDispositionInfoEx, &fileInfoEx, sizeof(fileInfoEx)))
            {
                auto const err = ::GetLastError();
                // The real error we're looking for is STATUS_CANNOT_DELETE, but that's mapped to ERROR_ACCESS_DENIED.
                if (err != ERROR_ACCESS_DENIED)
                {
#endif
                    FILE_DISPOSITION_INFO fileInfo{};
                    fileInfo.DeleteFile = TRUE;
                    RETURN_IF_WIN32_BOOL_FALSE(SetFileInformationByHandle(deleteHandle, FileDispositionInfo, &fileInfo, sizeof(fileInfo)));
#if (NTDDI_VERSION >= NTDDI_WIN10_RS1)
                }
                else
                {
                    RETURN_WIN32(err);
                }
            }
#endif
        }
        else
        {
            RETURN_IF_WIN32_BOOL_FALSE(::RemoveDirectoryW(path.get()));
        }
    }
    return S_OK;
}

#ifdef WIL_ENABLE_EXCEPTIONS
//! Recursively deletes a directory and everything beneath it, throwing on failure.
//! The exception-based counterpart to @ref RemoveDirectoryRecursiveNoThrow; see that function for details.
//! @param path The root directory to delete.
//! @param options Flags controlling the delete.
inline void RemoveDirectoryRecursive(PCWSTR path, RemoveDirectoryOptions options = RemoveDirectoryOptions::None)
{
    THROW_IF_FAILED(RemoveDirectoryRecursiveNoThrow(path, options));
}
#endif // WIL_ENABLE_EXCEPTIONS

//! Range and forward iterator over a Win32 buffer whose elements are chained by a `NextEntryOffset` field.
//! Several Win32 APIs fill a single buffer with variable-length elements, each storing the byte offset to the next element in a
//! `NextEntryOffset` member (0 marks the last element). This type walks that chain and also acts as its own range, so it can be
//! used directly in a range-based `for` loop. Applicable element types include `FILE_STREAM_INFO`, `FILE_ID_BOTH_DIR_INFO`,
//! `FILE_FULL_DIR_INFO`, `FILE_ID_EXTD_DIR_INFO`, and `FILE_NOTIFY_INFORMATION`. Obtain one from
//! @ref create_next_entry_offset_iterator.
//! ~~~
//! // FILE_STREAM_INFO elements (a file's data streams) are chained by NextEntryOffset.
//! auto streams = wil::GetFileInfo<FileStreamInfo>(fileHandle);
//! for (auto const& stream : wil::create_next_entry_offset_iterator(streams.get()))
//! {
//!     // StreamName is counted by StreamNameLength (in bytes) and is not null-terminated.
//!     std::wstring_view name{stream.StreamName, stream.StreamNameLength / sizeof(WCHAR)};
//!     totalStreamBytes += stream.StreamSize.QuadPart;
//! }
//! ~~~
//! @tparam T The element type stored in the buffer; it must expose a `NextEntryOffset` member.
template <typename T>
struct next_entry_offset_iterator
{
    // Fulfill std::iterator_traits requirements
    using difference_type = ptrdiff_t; //!< Signed distance between two iterators.
    using value_type = T;              //!< The type of the elements the iterator refers to.
    using pointer = const T*;          //!< Pointer to a (const) element.
    using reference = const T&;        //!< Reference to a (const) element.
#if WIL_USE_STL
    using iterator_category = ::std::forward_iterator_tag; //!< Type satisfies LegacyForwardIterator requirements.
#endif

    //! Constructs an iterator over the elements starting at `iterable`, or an end iterator when `iterable` is null/not specified.
    next_entry_offset_iterator(T* iterable = __nullptr) : current_(iterable)
    {
    }

    //! Returns `true` when the two iterators refer to different elements
    WI_NODISCARD bool operator!=(const next_entry_offset_iterator& other) const
    {
        return current_ != other.current_;
    }

    //! Pre-increment: advances to the next element in the chain (or to the end when the current element is the last).
    next_entry_offset_iterator& operator++()
    {
        current_ = (current_->NextEntryOffset != 0)
                       ? reinterpret_cast<T*>(reinterpret_cast<unsigned char*>(current_) + current_->NextEntryOffset)
                       : __nullptr;
        return *this;
    }

    //! Post-increment: advances to the next element, returning an unmodified copy of `this`.
    next_entry_offset_iterator operator++(int)
    {
        auto copy = *this;
        ++(*this);
        return copy;
    }

    //! Returns a reference to the current element.
    WI_NODISCARD reference operator*() const WI_NOEXCEPT
    {
        return *current_;
    }
    //! Returns a pointer to the current element.
    WI_NODISCARD pointer operator->() const WI_NOEXCEPT
    {
        return current_;
    }

    //! Returns a copy of this iterator, enabling range-based `for`.
    next_entry_offset_iterator<T> begin()
    {
        return *this;
    }
    //! Returns the past-the-end iterator, enabling range based `for`.
    next_entry_offset_iterator<T> end()
    {
        return next_entry_offset_iterator<T>();
    }

    T* current_; //!< Pointer to the current element, or null for the end iterator.
};

//! Creates a @ref next_entry_offset_iterator over the `NextEntryOffset`-chained range beginning at `p`.
//! @tparam T The element type; it must expose a `NextEntryOffset` member.
//! @param p Pointer to the first element in the buffer.
//! @return A @ref next_entry_offset_iterator that can be used directly in a range-based `for` loop.
template <typename T>
next_entry_offset_iterator<T> create_next_entry_offset_iterator(T* p)
{
    return next_entry_offset_iterator<T>(p);
}

#pragma region Folder Watcher
//! Identifies the kind of change reported to a @ref wil::folder_change_reader_t callback.
enum class FolderChangeEvent : DWORD
{
    //! The change buffer overflowed and events were lost; the callback should resynchronize its own state.
    ChangesLost = 0,
    //! A file or subdirectory was added.
    Added = FILE_ACTION_ADDED,
    //! A file or subdirectory was removed.
    Removed = FILE_ACTION_REMOVED,
    //! A file or subdirectory was modified.
    //! This is delivered for a change to one of the watched non-name properties (attributes, size, last-write time, or the
    //! security descriptor), as selected by the @ref wil::FolderChangeEvents flags the watcher was created with.
    Modified = FILE_ACTION_MODIFIED,
    //! A file or subdirectory was renamed; the reported name is the old one.
    RenameOldName = FILE_ACTION_RENAMED_OLD_NAME,
    //! A file or subdirectory was renamed; the reported name is the new one.
    RenameNewName = FILE_ACTION_RENAMED_NEW_NAME,
};

//! Flags selecting which categories of change a folder watcher or reader is notified about.
enum class FolderChangeEvents : DWORD
{
    //! Do not report any changes.
    None = 0,
    //! Creation, deletion, or renaming of a file.
    FileName = FILE_NOTIFY_CHANGE_FILE_NAME,
    //! Creation, deletion, or renaming of a subdirectory.
    DirectoryName = FILE_NOTIFY_CHANGE_DIR_NAME,
    //! Changes to a file or directory's attributes.
    Attributes = FILE_NOTIFY_CHANGE_ATTRIBUTES,
    //! Changes to a file's size (reported when flushed to disk).
    FileSize = FILE_NOTIFY_CHANGE_SIZE,
    //! Changes to a file's last-write time (reported when flushed to disk).
    LastWriteTime = FILE_NOTIFY_CHANGE_LAST_WRITE,
    //! Changes to a security descriptor (ACL).
    Security = FILE_NOTIFY_CHANGE_SECURITY,
    //! Every change category above.
    All = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE |
          FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SECURITY
};
DEFINE_ENUM_FLAG_OPERATORS(FolderChangeEvents);

/// @cond
namespace details
{
    struct folder_watcher_state
    {
        folder_watcher_state(wistd::function<void()>&& callback) : m_callback(wistd::move(callback))
        {
        }
        wistd::function<void()> m_callback;
        // Order is important, need to close the thread pool wait before the change handle.
        unique_hfind_change m_findChangeHandle;
        unique_threadpool_wait m_threadPoolWait;
    };

    inline void delete_folder_watcher_state(_In_opt_ folder_watcher_state* storage)
    {
        delete storage;
    }

    typedef resource_policy<folder_watcher_state*, decltype(&details::delete_folder_watcher_state), details::delete_folder_watcher_state, details::pointer_access_none>
        folder_watcher_state_resource_policy;
} // namespace details
/// @endcond

//! Watches a directory and invokes a callback on each change, without reporting what changed.
//! This template is the implementation behind the folder-watcher aliases and is not meant to be used directly: obtain one from
//! @ref make_folder_watcher or @ref make_folder_watcher_nothrow, held in a @ref unique_folder_watcher or
//! @ref unique_folder_watcher_nothrow. Use @ref make_folder_change_reader or @ref make_folder_change_reader_nothrow when the
//! specific change and affected file name are needed.
template <typename storage_t, typename err_policy = err_exception_policy>
class folder_watcher_t : public storage_t
{
public:
    //! Forwards constructor arguments to the underlying storage.
    template <typename... args_t>
    explicit folder_watcher_t(args_t&&... args) WI_NOEXCEPT : storage_t(wistd::forward<args_t>(args)...)
    {
    }

    //! The result type of @ref create.
    typedef typename err_policy::result result;

    //! Constructs the watcher and immediately starts watching by calling @ref create.
    //! @note Available only under the throwing and fail-fast policies.
    folder_watcher_t(PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void()>&& callback)
    {
        static_assert(wistd::is_same<void, result>::value, "this constructor requires exceptions; use the create method");
        create(folderToWatch, isRecursive, filter, wistd::move(callback));
    }

    //! Starts watching `folderToWatch`, invoking `callback` for each change matching `filter` (see @ref FolderChangeEvents).
    //! Prefer @ref make_folder_watcher / @ref make_folder_watcher_nothrow, which call this for you.
    result create(PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void()>&& callback)
    {
        return err_policy::HResult(create_common(folderToWatch, isRecursive, filter, wistd::move(callback)));
    }

private:
    // Factored into a standalone function to support Clang which does not support conversion of stateless lambdas
    // to __stdcall
    static void __stdcall callback(PTP_CALLBACK_INSTANCE /*Instance*/, void* context, TP_WAIT* pThreadPoolWait, TP_WAIT_RESULT /*result*/)
    {
        auto watcherState = static_cast<details::folder_watcher_state*>(context);
        watcherState->m_callback();

        // Rearm the wait. Should not fail with valid parameters.
        FindNextChangeNotification(watcherState->m_findChangeHandle.get());
        SetThreadpoolWait(pThreadPoolWait, watcherState->m_findChangeHandle.get(), __nullptr);
    }

    // This function exists to avoid template expansion of this code based on err_policy.
    HRESULT create_common(PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void()>&& callback)
    {
        wistd::unique_ptr<details::folder_watcher_state> watcherState(new (std::nothrow)
                                                                          details::folder_watcher_state(wistd::move(callback)));
        RETURN_IF_NULL_ALLOC(watcherState);

        watcherState->m_findChangeHandle.reset(FindFirstChangeNotificationW(folderToWatch, isRecursive, static_cast<DWORD>(filter)));
        RETURN_LAST_ERROR_IF(!watcherState->m_findChangeHandle);

        watcherState->m_threadPoolWait.reset(CreateThreadpoolWait(&folder_watcher_t::callback, watcherState.get(), __nullptr));
        RETURN_LAST_ERROR_IF(!watcherState->m_threadPoolWait);
        this->reset(watcherState.release()); // no more failures after this, pass ownership
        SetThreadpoolWait(this->get()->m_threadPoolWait.get(), this->get()->m_findChangeHandle.get(), __nullptr);
        return S_OK;
    }
};

//! A @ref folder_watcher_t that reports failures through an `HRESULT`.
typedef unique_any_t<folder_watcher_t<details::unique_storage<details::folder_watcher_state_resource_policy>, err_returncode_policy>> unique_folder_watcher_nothrow;

//! Creates a @ref unique_folder_watcher_nothrow watching `folderToWatch`, returning it by value.
//! Test the returned object for validity before relying on it; failures are not propagated.
//! ~~~
//! auto watcher = wil::make_folder_watcher_nothrow(folderPath, true, wil::FolderChangeEvents::All, [] {
//!     // Respond to a change
//! });
//! if (!watcher)
//! {
//!     // Handle errors
//! }
//! ~~~
//! @param folderToWatch Path of the directory to watch.
//! @param isRecursive `true` to also watch all subdirectories; `false` to watch only `folderToWatch` itself.
//! @param filter The categories of change to report.
//! @param callback Invoked (with no arguments) on a thread-pool thread each time a matching change occurs.
//! @return A @ref unique_folder_watcher_nothrow that evaluates to `false` (empty) if the watch could not be started.
inline unique_folder_watcher_nothrow make_folder_watcher_nothrow(
    PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void()>&& callback) WI_NOEXCEPT
{
    unique_folder_watcher_nothrow watcher;
    watcher.create(folderToWatch, isRecursive, filter, wistd::move(callback));
    return watcher; // caller must test for success using if (watcher)
}

#ifdef WIL_ENABLE_EXCEPTIONS
//! A @ref folder_watcher_t that throws on failure.
typedef unique_any_t<folder_watcher_t<details::unique_storage<details::folder_watcher_state_resource_policy>, err_exception_policy>> unique_folder_watcher;

//! Creates a @ref unique_folder_watcher watching `folderToWatch`, throwing on failure.
//! The exception-based counterpart to @ref make_folder_watcher_nothrow; see that function for details.
//! @note Because this function throws on failure, the returned watcher is always valid and need not be tested for validity.
inline unique_folder_watcher make_folder_watcher(
    PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void()>&& callback)
{
    return unique_folder_watcher(folderToWatch, isRecursive, filter, wistd::move(callback));
}
#endif // WIL_ENABLE_EXCEPTIONS

#pragma endregion

#pragma region Folder Reader

/// @cond
namespace details
{
    struct folder_change_reader_state
    {
        folder_change_reader_state(bool isRecursive, FolderChangeEvents filter, wistd::function<void(FolderChangeEvent, PCWSTR)>&& callback) :
            m_callback(wistd::move(callback)), m_isRecursive(isRecursive), m_filter(filter)
        {
        }

        ~folder_change_reader_state()
        {
            if (m_tpIo != __nullptr)
            {
                TP_IO* tpIo = m_tpIo;

                // Indicate to the callback function that this object is being torn
                // down.

                {
                    auto autoLock = m_cancelLock.lock_exclusive();
                    m_tpIo = __nullptr;
                }

                // Cancel IO to terminate the file system monitoring operation.

                if (m_folderHandle)
                {
                    BOOL cancelRes = CancelIoEx(m_folderHandle.get(), &m_overlapped);

                    // no pending operation to cancel. Maybe StartIo returned
                    // an error?
                    if (!(cancelRes == FALSE && ::GetLastError() == ERROR_NOT_FOUND))
                    {
                        DWORD bytesTransferredIgnored = 0;
                        GetOverlappedResult(m_folderHandle.get(), &m_overlapped, &bytesTransferredIgnored, TRUE);
                    }
                }

                // Wait for callbacks to complete.
                //
                // N.B. This is a blocking call and must not be made within a
                //      callback or within a lock which is taken inside the
                //      callback.

                WaitForThreadpoolIoCallbacks(tpIo, TRUE);

                // Close the directory handle before closing the thread pool I/O, as
                // CloseThreadpoolIo documents.

                m_folderHandle.reset();
                CloseThreadpoolIo(tpIo);
            }
        }

        HRESULT StartIo()
        {
            // Unfortunately we have to handle ref-counting of IOs on behalf of the
            // thread pool.
            StartThreadpoolIo(m_tpIo);
            HRESULT hr =
                ReadDirectoryChangesW(
                    m_folderHandle.get(), m_readBuffer, sizeof(m_readBuffer), m_isRecursive, static_cast<DWORD>(m_filter), __nullptr, &m_overlapped, __nullptr)
                    ? S_OK
                    : HRESULT_FROM_WIN32(::GetLastError());
            if (FAILED(hr))
            {
                // This operation does not have the usual semantic of returning
                // ERROR_IO_PENDING.
                // WI_ASSERT(hr != HRESULT_FROM_WIN32(ERROR_IO_PENDING));

                // If the operation failed for whatever reason, ensure the TP
                // ref counts are accurate.

                CancelThreadpoolIo(m_tpIo);
            }
            return hr;
        }

        // void (wil::FolderChangeEvent event, PCWSTR fileName)
        wistd::function<void(FolderChangeEvent, PCWSTR)> m_callback;
        unique_handle m_folderHandle;
        BOOL m_isRecursive = FALSE;
        FolderChangeEvents m_filter = FolderChangeEvents::None;
        OVERLAPPED m_overlapped{};
        TP_IO* m_tpIo = __nullptr;
        srwlock m_cancelLock;
        unsigned char m_readBuffer[4096]{}; // Consider alternative buffer sizes. With 512 byte buffer i was not able to observe overflow.
    };

    inline void delete_folder_change_reader_state(_In_opt_ folder_change_reader_state* storage)
    {
        delete storage;
    }

    typedef resource_policy<folder_change_reader_state*, decltype(&details::delete_folder_change_reader_state), details::delete_folder_change_reader_state, details::pointer_access_none>
        folder_change_reader_state_resource_policy;
} // namespace details
/// @endcond

//! Watches a directory and invokes a callback with the specific change and affected file name for each event.
//! This class is the implementation behind the folder-change-reader aliases and is not meant to be used directly: obtain one from
//! @ref make_folder_change_reader or @ref make_folder_change_reader_nothrow, held in a @ref unique_folder_change_reader or
//! @ref unique_folder_change_reader_nothrow. Each change is reported as a @ref FolderChangeEvent with the affected file name.
template <typename storage_t, typename err_policy = err_exception_policy>
class folder_change_reader_t : public storage_t
{
public:
    //! Forwards constructor arguments to the underlying storage.
    template <typename... args_t>
    explicit folder_change_reader_t(args_t&&... args) WI_NOEXCEPT : storage_t(wistd::forward<args_t>(args)...)
    {
    }

    //! The result type of @ref create.
    typedef typename err_policy::result result;

    //! Constructs the reader and immediately starts watching by calling @ref create.
    //! @note Available only under the throwing and fail-fast policies.
    folder_change_reader_t(
        PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void(FolderChangeEvent, PCWSTR)>&& callback)
    {
        static_assert(wistd::is_same<void, result>::value, "this constructor requires exceptions; use the create method");
        create(folderToWatch, isRecursive, filter, wistd::move(callback));
    }

    //! Starts watching `folderToWatch`, invoking `callback` for each change matching `filter` (see @ref FolderChangeEvents).
    //! Prefer @ref make_folder_change_reader / @ref make_folder_change_reader_nothrow, which call this for you.
    result create(PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void(FolderChangeEvent, PCWSTR)>&& callback)
    {
        return err_policy::HResult(create_common(folderToWatch, isRecursive, filter, wistd::move(callback)));
    }

    //! Returns a reference to the handle of the directory being watched.
    wil::unique_hfile& folder_handle()
    {
        return this->get()->m_folderHandle;
    }

private:
    // Factored into a standalone function to support Clang which does not support conversion of stateless lambdas
    // to __stdcall
    static void __stdcall callback(
        PTP_CALLBACK_INSTANCE /* Instance */, void* context, void* /*overlapped*/, ULONG result, ULONG_PTR /* BytesTransferred */, TP_IO* /* Io */)
    {
        auto readerState = static_cast<details::folder_change_reader_state*>(context);
        // WI_ASSERT(overlapped == &readerState->m_overlapped);

        if (result == ERROR_SUCCESS)
        {
            for (auto const& info :
                 create_next_entry_offset_iterator(reinterpret_cast<FILE_NOTIFY_INFORMATION*>(readerState->m_readBuffer)))
            {
                wchar_t relativeFileName[MAX_PATH];
                StringCchCopyNW(
                    relativeFileName, ARRAYSIZE(relativeFileName), info.FileName, info.FileNameLength / sizeof(info.FileName[0]));

                readerState->m_callback(static_cast<FolderChangeEvent>(info.Action), relativeFileName);
            }
        }
        else if (result == ERROR_NOTIFY_ENUM_DIR)
        {
            readerState->m_callback(FolderChangeEvent::ChangesLost, __nullptr);
        }
        else
        {
            // No need to requeue
            return;
        }

        // If the lock is held non-shared or the TP IO is nullptr, this
        // structure is being torn down. Otherwise, monitor for further
        // changes.
        auto autoLock = readerState->m_cancelLock.try_lock_shared();
        if (autoLock && readerState->m_tpIo)
        {
            readerState->StartIo(); // ignoring failure here
        }
    }

    // This function exists to avoid template expansion of this code based on err_policy.
    HRESULT create_common(
        PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void(FolderChangeEvent, PCWSTR)>&& callback)
    {
        wistd::unique_ptr<details::folder_change_reader_state> readerState(
            new (std::nothrow) details::folder_change_reader_state(isRecursive, filter, wistd::move(callback)));
        RETURN_IF_NULL_ALLOC(readerState);

        readerState->m_folderHandle.reset(CreateFileW(
            folderToWatch,
            FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_DELETE | FILE_SHARE_WRITE,
            __nullptr,
            OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
            __nullptr));
        RETURN_LAST_ERROR_IF(!readerState->m_folderHandle);

        readerState->m_tpIo =
            CreateThreadpoolIo(readerState->m_folderHandle.get(), &folder_change_reader_t::callback, readerState.get(), __nullptr);
        RETURN_LAST_ERROR_IF_NULL(readerState->m_tpIo);
        RETURN_IF_FAILED(readerState->StartIo());
        this->reset(readerState.release());
        return S_OK;
    }
};

//! A @ref folder_change_reader_t that reports failures through an `HRESULT` (usable without exceptions).
typedef unique_any_t<folder_change_reader_t<details::unique_storage<details::folder_change_reader_state_resource_policy>, err_returncode_policy>> unique_folder_change_reader_nothrow;

//! Creates a @ref unique_folder_change_reader_nothrow watching `folderToWatch`, returning it by value.
//! Test the returned object for validity before relying on it; failures are not propagated.
//! ~~~
//! auto reader = wil::make_folder_change_reader_nothrow(folderPath, true, wil::FolderChangeEvents::All,
//!     [](wil::FolderChangeEvent event, PCWSTR fileName) {
//!         // Respond to the change
//!     });
//! if (!reader)
//! {
//!     // Handle errors
//! }
//! ~~~
//! @param folderToWatch Path of the directory to watch.
//! @param isRecursive `true` to also watch all subdirectories; `false` to watch only `folderToWatch` itself.
//! @param filter The categories of change to report.
//! @param callback Invoked on a thread-pool thread for each change, receiving the @ref FolderChangeEvent and the affected file
//! name relative to `folderToWatch`, or null for @ref FolderChangeEvent::ChangesLost.
//! @return A @ref unique_folder_change_reader_nothrow that evaluates to `false` (empty) if the watch could not be started.
inline unique_folder_change_reader_nothrow make_folder_change_reader_nothrow(
    PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void(FolderChangeEvent, PCWSTR)>&& callback) WI_NOEXCEPT
{
    unique_folder_change_reader_nothrow watcher;
    watcher.create(folderToWatch, isRecursive, filter, wistd::move(callback));
    return watcher; // caller must test for success using if (watcher)
}

#ifdef WIL_ENABLE_EXCEPTIONS
//! A @ref folder_change_reader_t that throws on failure.
typedef unique_any_t<folder_change_reader_t<details::unique_storage<details::folder_change_reader_state_resource_policy>, err_exception_policy>> unique_folder_change_reader;

//! Creates a @ref unique_folder_change_reader watching `folderToWatch`, throwing on failure.
//! The exception-based counterpart to @ref make_folder_change_reader_nothrow; see that function for details.
//! @note Because this function throws on failure, the returned watcher is always valid and need not be tested for validity
inline unique_folder_change_reader make_folder_change_reader(
    PCWSTR folderToWatch, bool isRecursive, FolderChangeEvents filter, wistd::function<void(FolderChangeEvent, PCWSTR)>&& callback)
{
    return unique_folder_change_reader(folderToWatch, isRecursive, filter, wistd::move(callback));
}
#endif // WIL_ENABLE_EXCEPTIONS
#pragma endregion

//! Selects the volume-name form of the path returned by @ref wil::GetFinalPathNameByHandleW.
//! DOS and volume-GUID paths are always extended-length paths carrying the `\\?\` prefix.
enum class VolumePrefix
{
    Dos = VOLUME_NAME_DOS,         //!< Extended DOS device path, e.g. `\\?\C:\Users\...`.
    VolumeGuid = VOLUME_NAME_GUID, //!< Volume GUID path, e.g. `\\?\Volume{GUID}\Users\...`.
    None = VOLUME_NAME_NONE,       //!< Path from the volume root, with no drive or volume prefix, e.g. `\Users\...`.
    NtObjectName = VOLUME_NAME_NT, //!< Object Manager name, e.g. `\Device\HarddiskVolumeN\Users\...`; not usable with Win32 APIs.
};
//! Selects the form of the path returned by @ref wil::GetFinalPathNameByHandleW.
enum class PathOptions
{
    Normalized = FILE_NAME_NORMALIZED, //!< Return the normalized path (the default).
    Opened = FILE_NAME_OPENED,         //!< Return the path in the form originally used to open the file.
};
DEFINE_ENUM_FLAG_OPERATORS(PathOptions);

//! A strongly typed version of the Win32 API `GetFinalPathNameByHandleW`.
//! Returns the final path of an open file in an allocated buffer, in the form selected by `volumePrefix` and `options`. Passing
//! `VolumePrefix::None` is the strongly typed way to obtain the form otherwise produced by
//! `GetFileInformationByHandleEx(FileNameInfo)`.
//! @tparam string_type The WIL string type that receives the result, for example @ref wil::unique_cotaskmem_string.
//! @tparam stackBufferLength Size, in characters, of the initial on-stack buffer; a larger buffer is heap-allocated if needed.
//! @param fileHandle Handle to the open file whose final path to retrieve.
//! @param path Receives the final path in the requested form.
//! @param volumePrefix Selects the volume-name form of the result. Defaults to `VolumePrefix::Dos`.
//! @param options Selects the path form. Defaults to `PathOptions::Normalized`.
//! @return `S_OK` on success, or a failure `HRESULT`
template <typename string_type, size_t stackBufferLength = 256>
HRESULT GetFinalPathNameByHandleW(
    HANDLE fileHandle,
    string_type& path,
    wil::VolumePrefix volumePrefix = wil::VolumePrefix::Dos,
    wil::PathOptions options = wil::PathOptions::Normalized)
{
    return AdaptFixedSizeToAllocatedResult<string_type, stackBufferLength>(
        path, [&](_Out_writes_(valueLength) PWSTR value, size_t valueLength, _Out_ size_t* valueLengthNeededWithNull) -> HRESULT {
            *valueLengthNeededWithNull = ::GetFinalPathNameByHandleW(
                fileHandle, value, static_cast<DWORD>(valueLength), static_cast<DWORD>(volumePrefix) | static_cast<DWORD>(options));
            RETURN_LAST_ERROR_IF(*valueLengthNeededWithNull == 0);
            WI_ASSERT((*value != L'\0') == (*valueLengthNeededWithNull < valueLength));
            if (*valueLengthNeededWithNull < valueLength)
            {
                (*valueLengthNeededWithNull)++; // it fit, account for the null
            }
            return S_OK;
        });
}

#ifdef WIL_ENABLE_EXCEPTIONS
//! A strongly typed version of the Win32 API `GetFinalPathNameByHandleW` that returns the final path, throwing on failure.
//! The exception-based counterpart to
//! @ref wil::GetFinalPathNameByHandleW(HANDLE, string_type&, wil::VolumePrefix, wil::PathOptions) "the non-throwing overload";
//! see that overload for details.
template <typename string_type = wil::unique_cotaskmem_string, size_t stackBufferLength = 256>
string_type GetFinalPathNameByHandleW(
    HANDLE fileHandle, wil::VolumePrefix volumePrefix = wil::VolumePrefix::Dos, wil::PathOptions options = wil::PathOptions::Normalized)
{
    string_type result{};
    THROW_IF_FAILED((GetFinalPathNameByHandleW<string_type, stackBufferLength>(fileHandle, result, volumePrefix, options)));
    return result;
}
#endif

//! A strongly typed version of the Win32 API `GetCurrentDirectoryW`.
//! Returns the current directory in an allocated buffer so it can handle long paths.
//! @tparam string_type The WIL string type that receives the result, for example @ref wil::unique_cotaskmem_string.
//! @tparam stackBufferLength Size, in characters, of the initial on-stack buffer; a larger buffer is heap-allocated if needed.
//! @param path Receives the current directory.
//! @return `S_OK` on success, or a failure `HRESULT` from the underlying `GetCurrentDirectoryW` or the allocation.
template <typename string_type, size_t stackBufferLength = 256>
HRESULT GetCurrentDirectoryW(string_type& path)
{
    return AdaptFixedSizeToAllocatedResult<string_type, stackBufferLength>(
        path, [&](_Out_writes_(valueLength) PWSTR value, size_t valueLength, _Out_ size_t* valueLengthNeededWithNull) -> HRESULT {
            *valueLengthNeededWithNull = ::GetCurrentDirectoryW(static_cast<DWORD>(valueLength), value);
            RETURN_LAST_ERROR_IF(*valueLengthNeededWithNull == 0);
            WI_ASSERT((*value != L'\0') == (*valueLengthNeededWithNull < valueLength));
            if (*valueLengthNeededWithNull < valueLength)
            {
                (*valueLengthNeededWithNull)++; // it fit, account for the null
            }
            return S_OK;
        });
}

#ifdef WIL_ENABLE_EXCEPTIONS
//! A strongly typed version of the Win32 API `GetCurrentDirectoryW` that returns the current directory, throwing on failure.
//! The exception-based counterpart to @ref wil::GetCurrentDirectoryW(string_type&) "the non-throwing overload"; see that overload
//! for details.
template <typename string_type = wil::unique_cotaskmem_string, size_t stackBufferLength = 256>
string_type GetCurrentDirectoryW()
{
    string_type result{};
    THROW_IF_FAILED((GetCurrentDirectoryW<string_type, stackBufferLength>(result)));
    return result;
}
#endif

// TODO: add support for these and other similar APIs.
// GetShortPathNameW()
// GetLongPathNameW()
// GetTempDirectory()

/// @cond
namespace details
{
    template <FILE_INFO_BY_HANDLE_CLASS infoClass>
    struct MapInfoClassToInfoStruct; // failure to map is a usage error caught by the compiler
#define MAP_INFOCLASS_TO_STRUCT(InfoClass, InfoStruct, IsFixed, Extra) \
    template <> \
    struct MapInfoClassToInfoStruct<InfoClass> \
    { \
        typedef InfoStruct type; \
        static bool const isFixed = IsFixed; \
        static size_t const extraSize = Extra; \
    };

    MAP_INFOCLASS_TO_STRUCT(FileBasicInfo, FILE_BASIC_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileStandardInfo, FILE_STANDARD_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileNameInfo, FILE_NAME_INFO, false, 64);
    MAP_INFOCLASS_TO_STRUCT(FileRenameInfo, FILE_RENAME_INFO, false, 64);
    MAP_INFOCLASS_TO_STRUCT(FileDispositionInfo, FILE_DISPOSITION_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileAllocationInfo, FILE_ALLOCATION_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileEndOfFileInfo, FILE_END_OF_FILE_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileStreamInfo, FILE_STREAM_INFO, false, 64);
    MAP_INFOCLASS_TO_STRUCT(FileCompressionInfo, FILE_COMPRESSION_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileAttributeTagInfo, FILE_ATTRIBUTE_TAG_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileIdBothDirectoryInfo, FILE_ID_BOTH_DIR_INFO, false, 8192);
    MAP_INFOCLASS_TO_STRUCT(FileIdBothDirectoryRestartInfo, FILE_ID_BOTH_DIR_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileIoPriorityHintInfo, FILE_IO_PRIORITY_HINT_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileRemoteProtocolInfo, FILE_REMOTE_PROTOCOL_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileFullDirectoryInfo, FILE_FULL_DIR_INFO, false, 8192);
    MAP_INFOCLASS_TO_STRUCT(FileFullDirectoryRestartInfo, FILE_FULL_DIR_INFO, true, 0);
#if (_WIN32_WINNT >= _WIN32_WINNT_WIN8)
    MAP_INFOCLASS_TO_STRUCT(FileStorageInfo, FILE_STORAGE_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileAlignmentInfo, FILE_ALIGNMENT_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileIdInfo, FILE_ID_INFO, true, 0);
    MAP_INFOCLASS_TO_STRUCT(FileIdExtdDirectoryInfo, FILE_ID_EXTD_DIR_INFO, false, 8192);
    MAP_INFOCLASS_TO_STRUCT(FileIdExtdDirectoryRestartInfo, FILE_ID_EXTD_DIR_INFO, true, 0);
#endif

    // Type unsafe version used in the implementation to avoid template bloat.
    inline HRESULT GetFileInfo(HANDLE fileHandle, FILE_INFO_BY_HANDLE_CLASS infoClass, size_t allocationSize, _Outptr_result_maybenull_ void** result)
    {
        *result = nullptr;

        // NOTE: We need to use '::operator new' here because we return as 'unique_ptr<T>' instead of 'unique_ptr<T[]>'
        // and 'delete' is incompatible with 'new[]' (say, if we allocate an array of bytes with 'char[]'). Note that it
        // _is_ valid to allocate with '::operator new' and deallocate with 'delete ptr' so long as the type of 'ptr'
        // does not have class-specific allocation functions and 'ptr' points to an object of the specified type.

        // default_delete does not handle pointer-to-void
        struct void_deleter
        {
            void operator()(void* ptr) WI_NOEXCEPT
            {
                ::operator delete(ptr);
            }
        };

        wistd::unique_ptr<void, void_deleter> resultHolder(::operator new(allocationSize, std::nothrow));
        RETURN_IF_NULL_ALLOC(resultHolder);

        for (;;)
        {
            if (GetFileInformationByHandleEx(fileHandle, infoClass, resultHolder.get(), static_cast<DWORD>(allocationSize)))
            {
                *result = resultHolder.release();
                break;
            }
            else
            {
                DWORD const lastError = ::GetLastError();
                if (lastError == ERROR_MORE_DATA)
                {
                    allocationSize *= 2;
                    resultHolder.reset(::operator new(allocationSize, std::nothrow));
                    RETURN_IF_NULL_ALLOC(resultHolder);
                }
                else if (lastError == ERROR_NO_MORE_FILES) // for folder enumeration cases
                {
                    break;
                }
                else if (lastError == ERROR_INVALID_PARAMETER) // operation not supported by file system
                {
                    return HRESULT_FROM_WIN32(lastError);
                }
                else if ((lastError == ERROR_HANDLE_EOF) && (infoClass == FileStreamInfo))
                {
                    break;
                }
                else
                {
                    RETURN_WIN32(lastError);
                }
            }
        }
        return S_OK;
    }
} // namespace details
/// @endcond

/** Get file information for a variable-sized structure.
~~~
wistd::unique_ptr<FILE_NAME_INFO> fileNameInfo;
RETURN_IF_FAILED(GetFileInfoNoThrow<FileNameInfo>(fileHandle, fileNameInfo));
~~~
@tparam infoClass The `FILE_INFO_BY_HANDLE_CLASS` selecting which information to retrieve. This overload is enabled only for
classes that map to a variable-sized structure; classes with a fixed-sized structure select a separate overload.
@param fileHandle Handle to the file to query.
@param result Receives an owning pointer to the newly allocated information structure.
@return `S_OK` on success, or a failure `HRESULT`. */
template <FILE_INFO_BY_HANDLE_CLASS infoClass, typename wistd::enable_if<!details::MapInfoClassToInfoStruct<infoClass>::isFixed, int>::type = 0>
HRESULT GetFileInfoNoThrow(HANDLE fileHandle, wistd::unique_ptr<typename details::MapInfoClassToInfoStruct<infoClass>::type>& result) WI_NOEXCEPT
{
#ifdef __STDCPP_DEFAULT_NEW_ALIGNMENT__
    static_assert(
        __STDCPP_DEFAULT_NEW_ALIGNMENT__ >= alignof(typename details::MapInfoClassToInfoStruct<infoClass>::type),
        "Memory allocated by 'details::GetFileInfo' may not be aligned correctly");
#endif
    void* rawResult;
    HRESULT hr = details::GetFileInfo(
        fileHandle,
        infoClass,
        sizeof(typename details::MapInfoClassToInfoStruct<infoClass>::type) + details::MapInfoClassToInfoStruct<infoClass>::extraSize,
        &rawResult);
    result.reset(static_cast<typename details::MapInfoClassToInfoStruct<infoClass>::type*>(rawResult));
    RETURN_HR_IF_EXPECTED(hr, hr == E_INVALIDARG); // operation not supported by file system
    RETURN_IF_FAILED(hr);
    return S_OK;
}

/** Get file information for a fixed-sized structure.
~~~
FILE_BASIC_INFO fileBasicInfo;
RETURN_IF_FAILED(GetFileInfoNoThrow<FileBasicInfo>(fileHandle, &fileBasicInfo));
~~~
@tparam infoClass The `FILE_INFO_BY_HANDLE_CLASS` selecting which information to retrieve. This overload is enabled only for
classes that map to a fixed-sized structure; classes with a variable-sized structure select a separate overload.
@param fileHandle Handle to the file to query.
@param result Points to the caller-provided structure that receives the information.
@return `S_OK` on success, or a failure `HRESULT`. */
template <FILE_INFO_BY_HANDLE_CLASS infoClass, typename wistd::enable_if<details::MapInfoClassToInfoStruct<infoClass>::isFixed, int>::type = 0>
HRESULT GetFileInfoNoThrow(HANDLE fileHandle, _Out_ typename details::MapInfoClassToInfoStruct<infoClass>::type* result) WI_NOEXCEPT
{
    const HRESULT hr =
        GetFileInformationByHandleEx(fileHandle, infoClass, result, sizeof(*result)) ? S_OK : HRESULT_FROM_WIN32(::GetLastError());
    RETURN_HR_IF_EXPECTED(hr, hr == E_INVALIDARG); // operation not supported by file system
    RETURN_IF_FAILED(hr);
    return S_OK;
}

//! Opens an existing file only if it is neither a symbolic link nor a hard link.
//! On success `fileHandle` receives a handle opened without delete access, preventing the file from being replaced while the
//! handle is held. This closes a time-of-check/time-of-use (TOCTOU) window.
//! @param path The file to open and validate.
//! @param fileHandle Receives the opened handle on success.
//! @return `S_OK` if `path` is a normal, non-linked file; `HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME)` if it is a soft or hard link;
//! otherwise a failure `HRESULT` from the underlying filesystem APIs.
inline HRESULT CreateFileAndEnsureNotLinked(PCWSTR path, wil::unique_hfile& fileHandle)
{
    // Open handles to the original path and to the final path and compare each file's information
    // to verify they are the same file. If they are different, the file is a soft link.
    fileHandle.reset(CreateFileW(
        path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    RETURN_LAST_ERROR_IF(!fileHandle);
    BY_HANDLE_FILE_INFORMATION fileInfo;
    RETURN_IF_WIN32_BOOL_FALSE(GetFileInformationByHandle(fileHandle.get(), &fileInfo));

    // Open a handle without the reparse point flag to get the final path in case it is a soft link.
    wil::unique_hfile finalPathHandle(CreateFileW(path, 0, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    RETURN_LAST_ERROR_IF(!finalPathHandle);
    BY_HANDLE_FILE_INFORMATION finalFileInfo;
    RETURN_IF_WIN32_BOOL_FALSE(GetFileInformationByHandle(finalPathHandle.get(), &finalFileInfo));
    finalPathHandle.reset();

    // The low and high indices and volume serial number uniquely identify a file. These must match if they are the same file.
    const bool isSoftLink =
        ((fileInfo.nFileIndexLow != finalFileInfo.nFileIndexLow) || (fileInfo.nFileIndexHigh != finalFileInfo.nFileIndexHigh) ||
         (fileInfo.dwVolumeSerialNumber != finalFileInfo.dwVolumeSerialNumber));

    // Return failure if it is a soft link or a hard link (number of links greater than 1).
    RETURN_HR_IF(HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME), (isSoftLink || fileInfo.nNumberOfLinks > 1));

    return S_OK;
}

#ifdef WIL_ENABLE_EXCEPTIONS
/** Get file information for a fixed-sized structure, returning it by value and throwing on failure.
The exception-based counterpart to @ref wil::GetFileInfoNoThrow; see that function for details. */
template <FILE_INFO_BY_HANDLE_CLASS infoClass, typename wistd::enable_if<details::MapInfoClassToInfoStruct<infoClass>::isFixed, int>::type = 0>
typename details::MapInfoClassToInfoStruct<infoClass>::type GetFileInfo(HANDLE fileHandle)
{
    typename details::MapInfoClassToInfoStruct<infoClass>::type result{};
    THROW_IF_FAILED(GetFileInfoNoThrow<infoClass>(fileHandle, &result));
    return result;
}

/** Get file information for a variable-sized structure, returning an owning pointer and throwing on failure.
The exception-based counterpart to @ref wil::GetFileInfoNoThrow; see that function for details. */
template <FILE_INFO_BY_HANDLE_CLASS infoClass, typename wistd::enable_if<!details::MapInfoClassToInfoStruct<infoClass>::isFixed, int>::type = 0>
wistd::unique_ptr<typename details::MapInfoClassToInfoStruct<infoClass>::type> GetFileInfo(HANDLE fileHandle)
{
    wistd::unique_ptr<typename details::MapInfoClassToInfoStruct<infoClass>::type> result;
    THROW_IF_FAILED(GetFileInfoNoThrow<infoClass>(fileHandle, result));
    return result;
}

// Helpers to make the CreateFileW API easier to use.
// https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-createfilew

//! A file handle paired with the `GetLastError()` value captured when the file was opened.
//! Returned by the non-throwing `try_*` file helpers (such as @ref try_open_file and @ref try_create_new_file) so a caller can
//! examine both the handle and the error code even when the open fails. It is intended to be consumed with a structured binding.
//! ~~~
//! auto [file, error] = wil::try_open_or_create_file(path);
//! if (!file)
//! {
//!     // The open failed; 'error' holds the reason.
//! }
//! else if (error == ERROR_ALREADY_EXISTS)
//! {
//!     // Success: opened an existing file.
//! }
//! else
//! {
//!     // Success: created a new file.
//! }
//! ~~~
//! @note Test the file handle for validity (for example in a boolean expression) to determine success; do not treat a non-zero
//! `last_error` as failure, since some open dispositions report a non-zero code even when they succeed.
struct file_and_error_result
{
    //! Constructs the result from a raw file handle and an error code.
    //! Used by the various file open/create helpers.
    file_and_error_result(HANDLE file_handle, DWORD error) : file(file_handle), last_error(error)
    {
    }

    //! The opened file handle; empty (invalid) when the open failed.
    wil::unique_hfile file;
    //! The `GetLastError()` value captured immediately after `CreateFileW` returns.
    //! For example, `CREATE_ALWAYS` and `OPEN_ALWAYS` report `ERROR_ALREADY_EXISTS` (not `ERROR_SUCCESS`) when the file already
    //! existed, despite succeeding and returning a valid file handle.
    DWORD last_error{};
};

/** Opens an existing file using `OPEN_EXISTING`.
~~~
auto [handle, error] = wil::try_open_file(filePath.c_str());
~~~
@param path The path of the file to open.
@param dwDesiredAccess The requested access rights, passed as `CreateFileW`'s `dwDesiredAccess` (e.g. `GENERIC_READ`).
@param dwShareMode The sharing mode, passed as `CreateFileW`'s `dwShareMode` (e.g. `FILE_SHARE_READ`).
@param dwFlagsAndAttributes The flags and attributes, passed as `CreateFileW`'s `dwFlagsAndAttributes`.
@param inheritHandle Whether the returned handle may be inherited by child processes.
@return A @ref file_and_error_result holding the resulting file handle and error code. */
inline file_and_error_result try_open_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ,
    DWORD dwShareMode = FILE_SHARE_READ,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    bool inheritHandle = false) noexcept
{
    SECURITY_ATTRIBUTES secAttributes{sizeof(secAttributes)};
    secAttributes.bInheritHandle = inheritHandle;
    auto handle = CreateFileW(path, dwDesiredAccess, dwShareMode, &secAttributes, OPEN_EXISTING, dwFlagsAndAttributes, nullptr);
    return {handle, ::GetLastError()};
}

/** Opens an existing file using `OPEN_EXISTING`, throwing on failure.
The exception-based counterpart to @ref try_open_file; see that function for details. */
inline wil::unique_hfile open_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ,
    DWORD dwShareMode = FILE_SHARE_READ,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    bool inheritHandle = false)
{
    auto result = try_open_file(path, dwDesiredAccess, dwShareMode, dwFlagsAndAttributes, inheritHandle);
    THROW_WIN32_IF(result.last_error, !result.file.is_valid());
    return wistd::move(result.file);
}

/// @cond
namespace details
{
    template <DWORD dwCreateDisposition>
    file_and_error_result create_file(
        PCWSTR path, DWORD dwDesiredAccess, DWORD dwShareMode, LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) noexcept
    {
        auto handle = CreateFileW(
            path, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwCreateDisposition, dwFlagsAndAttributes, hTemplateFile);
        return {handle, ::GetLastError()};
    }
} // namespace details
/// @endcond

/** Creates a new file using `CREATE_NEW`.
~~~
auto [handle, error] = wil::try_create_new_file(filePath.c_str());
~~~
@param path The path of the file to create.
@param dwDesiredAccess The requested access rights, passed as `CreateFileW`'s `dwDesiredAccess`.
@param dwShareMode The sharing mode, passed as `CreateFileW`'s `dwShareMode` (e.g. `FILE_SHARE_READ`).
@param lpSecurityAttributes Optional `SECURITY_ATTRIBUTES`, or null for the defaults, passed as `CreateFileW`'s
`lpSecurityAttributes`.
@param dwFlagsAndAttributes The flags and attributes, passed as `CreateFileW`'s `dwFlagsAndAttributes`.
@param hTemplateFile Optional handle to a template file supplying attributes for the new file, or null, passed as `CreateFileW`'s
`hTemplateFile`.
@return A @ref file_and_error_result holding the resulting file handle and error code. */
inline file_and_error_result try_create_new_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ | GENERIC_WRITE,
    DWORD dwShareMode = FILE_SHARE_READ,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes = nullptr,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    HANDLE hTemplateFile = nullptr) noexcept
{
    return details::create_file<CREATE_NEW>(path, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwFlagsAndAttributes, hTemplateFile);
}

/** Opens or creates a file using `OPEN_ALWAYS`.
~~~
auto [handle, error] = wil::try_open_or_create_file(filePath.c_str());
~~~
@param path The path of the file to open or create.
@param dwDesiredAccess The requested access rights, passed as `CreateFileW`'s `dwDesiredAccess`.
@param dwShareMode The sharing mode, passed as `CreateFileW`'s `dwShareMode` (e.g. `FILE_SHARE_READ`).
@param lpSecurityAttributes Optional `SECURITY_ATTRIBUTES`, or null for the defaults, passed as `CreateFileW`'s
`lpSecurityAttributes`.
@param dwFlagsAndAttributes The flags and attributes, passed as `CreateFileW`'s `dwFlagsAndAttributes`.
@param hTemplateFile Optional handle to a template file supplying attributes for creating the file if it doesn't already exist, or
null, passed as `CreateFileW`'s `hTemplateFile`.
@return A @ref file_and_error_result holding the resulting file handle and error code. */
inline file_and_error_result try_open_or_create_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ | GENERIC_WRITE,
    DWORD dwShareMode = FILE_SHARE_READ,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes = nullptr,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    HANDLE hTemplateFile = nullptr) noexcept
{
    return details::create_file<OPEN_ALWAYS>(path, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwFlagsAndAttributes, hTemplateFile);
}

/** Creates a new file or truncates an existing one using `CREATE_ALWAYS`.
~~~
auto [handle, error] = wil::try_open_or_truncate_existing_file(filePath.c_str());
~~~
@param path The path of the file to open or create.
@param dwDesiredAccess The requested access rights, passed as `CreateFileW`'s `dwDesiredAccess`.
@param dwShareMode The sharing mode, passed as `CreateFileW`'s `dwShareMode` (e.g. `FILE_SHARE_READ`).
@param lpSecurityAttributes Optional `SECURITY_ATTRIBUTES`, or null for the defaults, passed as `CreateFileW`'s
`lpSecurityAttributes`.
@param dwFlagsAndAttributes The flags and attributes, passed as `CreateFileW`'s `dwFlagsAndAttributes`.
@param hTemplateFile Optional handle to a template file supplying attributes for the created or overwritten file, or null, passed
as `CreateFileW`'s `hTemplateFile`.
@return A @ref file_and_error_result holding the resulting file handle and error code. */
inline file_and_error_result try_open_or_truncate_existing_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ | GENERIC_WRITE,
    DWORD dwShareMode = FILE_SHARE_READ,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes = nullptr,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    HANDLE hTemplateFile = nullptr) noexcept
{
    return details::create_file<CREATE_ALWAYS>(path, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwFlagsAndAttributes, hTemplateFile);
}

/** Opens and truncates an existing file using `TRUNCATE_EXISTING`.
~~~
auto [handle, error] = wil::try_truncate_existing_file(filePath.c_str());
~~~
@param path The path of the file to open.
@param dwDesiredAccess The requested access rights, passed as `CreateFileW`'s `dwDesiredAccess`.
@param dwShareMode The sharing mode, passed as `CreateFileW`'s `dwShareMode` (e.g. `FILE_SHARE_READ`).
@param lpSecurityAttributes Optional `SECURITY_ATTRIBUTES`, or null for the defaults, passed as `CreateFileW`'s
`lpSecurityAttributes`.
@param dwFlagsAndAttributes The flags and attributes, passed as `CreateFileW`'s `dwFlagsAndAttributes`.
@param hTemplateFile Optional template-file handle, passed as `CreateFileW`'s `hTemplateFile`; this is always ignored because
`TRUNCATE_EXISTING` only opens an existing file.
@return A @ref file_and_error_result holding the resulting file handle and error code. */
inline file_and_error_result try_truncate_existing_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ | GENERIC_WRITE | GENERIC_WRITE,
    DWORD dwShareMode = FILE_SHARE_READ,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes = nullptr,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    HANDLE hTemplateFile = nullptr) noexcept
{
    return details::create_file<TRUNCATE_EXISTING>(
        path, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwFlagsAndAttributes, hTemplateFile);
}

/** Creates a new file using `CREATE_NEW`, throwing on failure.
The exception-based counterpart to @ref try_create_new_file; see that function for details. */
inline wil::unique_hfile create_new_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ | GENERIC_WRITE,
    DWORD dwShareMode = FILE_SHARE_READ,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes = nullptr,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    HANDLE hTemplateFile = nullptr)
{
    auto result = try_create_new_file(path, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwFlagsAndAttributes, hTemplateFile);
    THROW_WIN32_IF(result.last_error, !result.file.is_valid());
    return wistd::move(result.file);
}

/** Opens or creates a file using `OPEN_ALWAYS`, throwing on failure.
The exception-based counterpart to @ref try_open_or_create_file; see that function for details. */
inline wil::unique_hfile open_or_create_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ | GENERIC_WRITE,
    DWORD dwShareMode = FILE_SHARE_READ,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes = nullptr,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    HANDLE hTemplateFile = nullptr)
{
    auto result = try_open_or_create_file(path, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwFlagsAndAttributes, hTemplateFile);
    THROW_WIN32_IF(result.last_error, !result.file.is_valid());
    return wistd::move(result.file);
}

/** Creates a new file or truncates an existing one using `CREATE_ALWAYS`, throwing on failure.
The exception-based counterpart to @ref try_open_or_truncate_existing_file; see that function for details. */
inline wil::unique_hfile open_or_truncate_existing_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ | GENERIC_WRITE,
    DWORD dwShareMode = FILE_SHARE_READ,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes = nullptr,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    HANDLE hTemplateFile = nullptr)
{
    auto result = try_open_or_truncate_existing_file(
        path, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwFlagsAndAttributes, hTemplateFile);
    THROW_WIN32_IF(result.last_error, !result.file.is_valid());
    return wistd::move(result.file);
}

/** Opens and truncates an existing file using `TRUNCATE_EXISTING`, throwing on failure.
The exception-based counterpart to @ref try_truncate_existing_file; see that function for details. */
inline wil::unique_hfile truncate_existing_file(
    PCWSTR path,
    DWORD dwDesiredAccess = GENERIC_READ | GENERIC_WRITE,
    DWORD dwShareMode = FILE_SHARE_READ,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes = nullptr,
    DWORD dwFlagsAndAttributes = FILE_ATTRIBUTE_NORMAL,
    HANDLE hTemplateFile = nullptr)
{
    auto result =
        try_truncate_existing_file(path, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwFlagsAndAttributes, hTemplateFile);
    THROW_WIN32_IF(result.last_error, !result.file.is_valid());
    return wistd::move(result.file);
}

#endif // WIL_ENABLE_EXCEPTIONS
#endif // WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP) && (_WIN32_WINNT >= _WIN32_WINNT_WIN7)
} // namespace wil

#ifndef WIL_NO_FILE_TYPE_OPERATORS
//! Returns whether two `FILE_ID_128` values are byte-for-byte identical.
//! @param left The first value to compare.
//! @param right The second value to compare.
//! @return `true` if `left` and `right` are identical; otherwise `false`.
inline bool operator==(const FILE_ID_128& left, const FILE_ID_128& right)
{
    return memcmp(&left, &right, sizeof(left)) == 0;
}

//! Returns whether two `FILE_ID_128` values differ.
//! @param left The first value to compare.
//! @param right The second value to compare.
//! @return `true` if `left` and `right` are not identical; otherwise `false`.
inline bool operator!=(const FILE_ID_128& left, const FILE_ID_128& right)
{
    return !operator==(left, right);
}
#endif

#endif // __WIL_FILESYSTEM_INCLUDED
