# Log-Structured File System Parser

A command-line tool written in C that reads and inspects a Log-Structured File System (LFS) disk image. Supports listing directory contents and reading file data.

## Features

- **Reads LFS disk images** by parsing the checkpoint region, imap, and inodes
- **`ls` operation** — recursively lists all files and directories in the image with metadata (permissions, size, modification time)
- **`cat` operation** — reads and prints the contents of a specific file by path
- Path resolution with `.` and `..` support
- Handles multi-block files and directories

## Usage

### Compile

```bash
gcc -o parse_lfs parse_lfs.c
```

### List files

```bash
./parse_lfs ls <image_path>
```

Outputs a recursive directory listing sorted alphabetically with files before directories at each level.

### Read a file

```bash
./parse_lfs cat <file_path> <image_path>
```

Prints the contents of the specified file from the disk image to stdout.

## LFS Image Layout

The parser expects a binary disk image with the following structure:

| Structure          | Description                                              |
|--------------------|----------------------------------------------------------|
| Checkpoint Region  | Image offset, number of imap pieces, and their locations |
| Imap               | Maps inode numbers to their disk offsets                  |
| Inodes             | File metadata — size, permissions, mtime, block pointers |
| Data Blocks        | Raw file and directory data                              |

Directory data blocks store entries as `filename,<4-byte inode number>` pairs.

## Project Structure

| File          | Description                                    |
|---------------|------------------------------------------------|
| `parse_lfs.c` | Main source — image parsing, ls, and cat logic |
| `parse_lfs.h` | Header — data structures and declarations      |
| `lib/lib.h`   | Shared library — `ls_print_file` helper        |
