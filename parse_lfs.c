#include "parse_lfs.h"
#include <stdlib.h>
#include <string.h>

CR checkpoint_region;
Imap imap;
Inode *inodes;

// helper func to get inode data from its inumber
Inode get_inode(uint inumber)
{
    for (uint i = 0; i < imap.num_entries; i++)
    {
        if (inodes[i].inumber == inumber)
            return inodes[i];
    }

    // inode not found, error (should not be possible)
    fprintf(stderr, "inode number %u not found\n", inumber);
    exit(-1);
}

void read_system(char *image_path)
{
    // open LFS image
    FILE *image = fopen(image_path, "rb");

    // read in metadata
    if (fread(&checkpoint_region.image_offset, sizeof(uint), 1, image) == 0)
        exit(-1);
    if (fread(&checkpoint_region.num_entries, sizeof(uint), 1, image) == 0)
        exit(-1);

    // allocate list of CR_entries
    checkpoint_region.entries = malloc(sizeof(CR_entry) * checkpoint_region.num_entries);

    imap.num_entries = 0;
    // read all imap location info
    for (uint i = 0; i < checkpoint_region.num_entries; i++)
    {
        // read each field and store it
        if (fread(&checkpoint_region.entries[i].inumber_start, sizeof(uint), 1, image) == 0)
            exit(-1);
        if (fread(&checkpoint_region.entries[i].inumber_end, sizeof(uint), 1, image) == 0)
            exit(-1);
        if (fread(&checkpoint_region.entries[i].imap_disk_offset, sizeof(uint), 1, image) == 0)
            exit(-1);

        // accumulate max total number of inodes
        imap.num_entries += checkpoint_region.entries[i].inumber_end - checkpoint_region.entries[i].inumber_start + 1;
    }

    // allocate max size of combined imap
    imap.entries = malloc(sizeof(Imap_entry) * imap.num_entries);

    // reset total number of entries
    imap.num_entries = 0;

    // populate combined imap
    for (uint i = 0; i < checkpoint_region.num_entries; i++)
    {
        // seek to the offset of the imap slice
        fseek(image, checkpoint_region.entries[i].imap_disk_offset, SEEK_SET);

        // read the amount of entries in this slice
        uint cur_num_entries;
        if (fread(&cur_num_entries, sizeof(uint), 1, image) == 0)
            exit(-1);

        // read and copy each mapping in the imap
        for (uint j = 0; j < cur_num_entries; j++)
        {
            // read and copy the mappings
            if (fread(&imap.entries[j + imap.num_entries].inumber, sizeof(uint), 1, image) == 0)
                exit(-1);
            if (fread(&imap.entries[j + imap.num_entries].inode_disk_offset, sizeof(uint), 1, image) == 0)
                exit(-1);
        }

        // update total number of entries
        imap.num_entries += cur_num_entries;
    }

    // reallocate imap entries to avoid excess memory use
    imap.entries = realloc(imap.entries, sizeof(Imap_entry) * imap.num_entries);

    // allocate size of inode list
    inodes = malloc(sizeof(Inode) * imap.num_entries);

    // read and copy inodes
    for (uint i = 0; i < imap.num_entries; i++)
    {
        // seek to the offset of the inode
        fseek(image, imap.entries[i].inode_disk_offset, SEEK_SET);

        // set inumber
        inodes[i].inumber = imap.entries[i].inumber;

        // read and copy inode metadata
        if (fread(&inodes[i].file_cursor, sizeof(uint), 1, image) == 0)
            exit(-1);
        if (fread(&inodes[i].size, sizeof(uint), 1, image) == 0)
            exit(-1);
        if (fread(&inodes[i].permissions, sizeof(mode_t), 1, image) == 0)
            exit(-1);
        if (fread(&inodes[i].mtime, sizeof(time_t), 1, image) == 0)
            exit(-1);
        if (fread(&inodes[i].num_direct_blocks, sizeof(uint), 1, image) == 0)
            exit(-1);

        // allocate size of data block offset list
        inodes[i].block_offsets = malloc(sizeof(DataBlockOffset) * inodes[i].num_direct_blocks);

        // read and copy data block offsets
        for (uint j = 0; j < inodes[i].num_direct_blocks; j++)
        {
            // read and copy data block offset
            if (fread(&inodes[i].block_offsets[j].direct_block_disk_offset, sizeof(uint), 1, image) == 0)
                exit(-1);
        }
    }

    // close LFS image
    fclose(image);
}

// recursively traverse file tree and populate list of files/directories
void ls_traverse_system(FILE *image, uint inode_number, char *name, char *cur_path, ls_info *info_list, uint depth, uint *rem_list_size)
{
    // is the inode belongs to a directory
    if (S_ISDIR(get_inode(inode_number).permissions))
    {
        // not root, add to info_list
        if (inode_number != 0)
        {
            info_list[*rem_list_size - 1].filename = name;
            info_list[*rem_list_size - 1].size = get_inode(inode_number).size;
            info_list[*rem_list_size - 1].permissions = get_inode(inode_number).permissions;
            info_list[*rem_list_size - 1].mtime = get_inode(inode_number).mtime;
            info_list[*rem_list_size - 1].depth = depth;
            info_list[*rem_list_size - 1].is_dir = 1;

            char *new_path = malloc(sizeof(char) * (strlen(cur_path) + strlen(name) + 1 + 1));
            strcpy(new_path, cur_path);
            strcat(new_path, name);
            strcat(new_path, "/");
            info_list[*rem_list_size - 1].full_path = new_path;
            *rem_list_size -= 1;
        }

        // track directory entry info across blocks
        int read_inode_num = 0;
        char *filename = NULL;
        uint filename_len = 0;
        unsigned char uint_buf[4];
        uint uint_bytes_remaining = 4;

        // read directory data -- doesnt work if the uint spans multiple blocks
        uint remaining_size = get_inode(inode_number).size;
        for (uint i = 0; i < get_inode(inode_number).num_direct_blocks; i++)
        {
            // seek to the data block
            fseek(image, get_inode(inode_number).block_offsets[i].direct_block_disk_offset, SEEK_SET);

            uint bytes_to_read;

            // full block of directory data
            if (i != get_inode(inode_number).num_direct_blocks - 1)
            {
                bytes_to_read = DATA_BLOCK_SIZE;

                // subtract current block size from the remaining
                remaining_size -= DATA_BLOCK_SIZE;
            }

            // final block/one block of directory data
            else
            {
                bytes_to_read = remaining_size;
            }

            uint total_bytes_read = 0;
            // traverse on directory members
            while (total_bytes_read != bytes_to_read)
            {
                // reading the inode number
                if (read_inode_num == 1)
                {
                    // read one byte of the uint and store in the buffer
                    char c = fgetc(image);
                    uint_buf[4 - uint_bytes_remaining] = c;
                    uint_bytes_remaining -= 1;
                    total_bytes_read += 1;

                    // we have read the whole uint, do the processing
                    if (uint_bytes_remaining == 0)
                    {
                        // copy the bytes of the uint into a uint
                        uint inode_num;
                        memcpy(&inode_num, uint_buf, 4);

                        // create new path
                        char *new_path;

                        if (inode_number == 0)
                        {
                            new_path = strdup(cur_path);
                        }
                        else
                        {
                            // double +1 is for null terminator and slash
                            new_path = malloc(sizeof(char) * (strlen(cur_path) + strlen(name) + 1 + 1));
                            strcpy(new_path, cur_path);
                            strcat(new_path, name);
                            strcat(new_path, "/");
                        }

                        // recurse on the member
                        ls_traverse_system(image, inode_num, strdup(filename), new_path, info_list, depth + 1, rem_list_size);

                        // re-seek to the place in the image we need to be in
                        fseek(image, get_inode(inode_number).block_offsets[i].direct_block_disk_offset + total_bytes_read, SEEK_SET);

                        read_inode_num = 0;
                        free(filename);
                        filename = NULL;
                        filename_len = 0;
                        uint_bytes_remaining = 4;
                    }
                }
                // reading characters of the filename
                else
                {
                    // get character
                    char c = fgetc(image);
                    // comma delimiter means next is the uint
                    if (c == ',')
                    {
                        filename = realloc(filename, filename_len + 1);
                        filename[filename_len] = '\0';
                        read_inode_num = 1;
                    }
                    // reading a character of the filename
                    else
                    {
                        filename = realloc(filename, filename_len + 1);
                        filename[filename_len] = c;
                        read_inode_num = 0;
                        filename_len += 1;
                    }
                    total_bytes_read += 1;
                }
            }
        }
    }

    // inode belongs to a file
    else
    {
        // set its members in the list
        info_list[*rem_list_size - 1].filename = name;
        info_list[*rem_list_size - 1].size = get_inode(inode_number).size;
        info_list[*rem_list_size - 1].permissions = get_inode(inode_number).permissions;
        info_list[*rem_list_size - 1].mtime = get_inode(inode_number).mtime;
        info_list[*rem_list_size - 1].depth = depth;
        info_list[*rem_list_size - 1].is_dir = 0;

        char *new_path = malloc(sizeof(char) * (strlen(cur_path) + strlen(name) + 1));
        strcpy(new_path, cur_path);
        strcat(new_path, name);
        info_list[*rem_list_size - 1].full_path = new_path;

        *rem_list_size -= 1;
    }

    free(cur_path);
}

// ls qsort comparator
static int ls_cmp(const void *a, const void *b)
{
    // type cast from void pointers
    const ls_info *info_a = a;
    const ls_info *info_b = b;

    // copy for splitting
    char *info_a_copy = strdup(info_a->full_path);
    char *info_b_copy = strdup(info_b->full_path);

    // allocate lists for split versions of paths
    char **a_split_path = malloc(sizeof(char *) * (info_a->depth + 1));
    char **b_split_path = malloc(sizeof(char *) * (info_b->depth + 1));
    uint a_index = 0;
    uint b_index = 0;

    // split a
    a_split_path[a_index++] = strtok(info_a_copy, "/");
    while ((a_split_path[a_index] = strtok(NULL, "/")))
    {
        a_index++;
    }

    // split b
    b_split_path[b_index++] = strtok(info_b_copy, "/");
    while ((b_split_path[b_index] = strtok(NULL, "/")))
    {
        b_index++;
    }

    // comparison based on depth
    for (uint i = 0; i < ((info_a->depth > info_b->depth) ? info_a->depth : info_b->depth); i++)
    {
        // b is deeper than a up to depth i
        if ((i >= info_a->depth) && (i < info_b->depth))
        {
            free(info_a_copy);
            free(info_b_copy);
            free(a_split_path);
            free(b_split_path);
            return -1;
        }

        // a is deeper than b up to depth i
        if ((i < info_a->depth) && (i >= info_b->depth))
        {
            free(info_a_copy);
            free(info_b_copy);
            free(a_split_path);
            free(b_split_path);
            return 1;
        }

        // both reach depth i, get file type at this level
        int is_dir_a = (i + 1 < info_a->depth) ? 1 : info_a->is_dir;
        int is_dir_b = (i + 1 < info_b->depth) ? 1 : info_b->is_dir;

        // if one is a directory and one isnt, directory is placed after
        if (is_dir_a != is_dir_b)
        {
            free(info_a_copy);
            free(info_b_copy);
            free(a_split_path);
            free(b_split_path);
            return is_dir_a - is_dir_b;
        }

        // both same file type, do alphabetical comparison at this depth
        int cmp = strcmp(a_split_path[i], b_split_path[i]);
        if (cmp != 0)
        {
            free(info_a_copy);
            free(info_b_copy);
            free(a_split_path);
            free(b_split_path);
            return cmp;
        }
    }

    // exactly the same somehow? should never happen
    int cmp = strcmp(info_a->full_path, info_b->full_path);
    free(info_a_copy);
    free(info_b_copy);
    free(a_split_path);
    free(b_split_path);
    return cmp;
}

// do ls operation
void lfs_ls(char *image_path)
{
    // open image
    FILE *image = fopen(image_path, "rb");

    // initialize list of files/directories with their relevant metadata (minus one is for ignoring root)
    uint info_list_size = imap.num_entries - 1;
    ls_info *info_list = malloc(sizeof(ls_info) * info_list_size);

    // recurse and start at the root
    ls_traverse_system(image, 0, NULL, strdup(""), info_list, 0, &info_list_size);
    info_list_size = imap.num_entries - 1;

    // get everything into the correct order
    qsort(info_list, info_list_size, sizeof(ls_info), ls_cmp);

    printf("/\n");
    for (uint i = 0; i < info_list_size; i++)
    {
        ls_print_file(info_list[i].filename, info_list[i].size, info_list[i].permissions, info_list[i].mtime, info_list[i].depth);
    }

    // free the temporary list
    for (uint i = 0; i < info_list_size; i++)
    {
        free(info_list[i].filename);
        free(info_list[i].full_path);
    }
    free(info_list);

    // close image
    fclose(image);
}

// recursively find the inode number of the file at the end of cur_split_path, error if not possible
uint cat_traverse_system(FILE *image, uint cur_inode_num, char **cur_split_path, uint cur_num_path_components)
{
    // we are at the final component, should be target file
    if (cur_num_path_components == 0)
    {
        // this component should be a file, if it is a directory then error
        if (S_ISDIR(get_inode(cur_inode_num).permissions))
        {
            return 0; // error value since 0 would be the root directory
        }

        return cur_inode_num;
    }

    // intermediate component, should be subdirectory
    else
    {
        // this component should be a directory, if it is not then panic
        if (!S_ISDIR(get_inode(cur_inode_num).permissions))
        {
            return 0;
        }

        // track directory entry info across blocks
        int read_inode_num = 0;
        char *filename = NULL;
        uint filename_len = 0;
        unsigned char uint_buf[4];
        uint uint_bytes_remaining = 4;
        // read directory data -- not entirely sure if this works with multiblock stuff but whatever
        uint remaining_size = get_inode(cur_inode_num).size;
        for (uint i = 0; i < get_inode(cur_inode_num).num_direct_blocks; i++)
        {
            // seek to the data block
            fseek(image, get_inode(cur_inode_num).block_offsets[i].direct_block_disk_offset, SEEK_SET);

            uint bytes_to_read;
            // full block of directory data
            if (i != get_inode(cur_inode_num).num_direct_blocks - 1)
            {
                bytes_to_read = DATA_BLOCK_SIZE;

                // subtract current block size from the remaining
                remaining_size -= DATA_BLOCK_SIZE;
            }
            // final block/one block of directory data
            else
            {
                bytes_to_read = remaining_size;
            }

            uint total_bytes_read = 0;
            // traverse on directory members
            while (total_bytes_read != bytes_to_read)
            {
                // reading the inode number
                if (read_inode_num == 1)
                {
                    // read one byte of the uint and store in the buffer
                    char c = fgetc(image);
                    uint_buf[4 - uint_bytes_remaining] = c;
                    uint_bytes_remaining -= 1;
                    total_bytes_read += 1;

                    // we have read the whole uint, do the processing
                    if (uint_bytes_remaining == 0)
                    {
                        // copy the bytes of the uint into a uint
                        uint inode_num;
                        memcpy(&inode_num, uint_buf, 4);

                        // recurse on the member if it is the one we want
                        if (strcmp(cur_split_path[0], filename) == 0)
                        {
                            free(filename);
                            return cat_traverse_system(image, inode_num, cur_split_path + 1, cur_num_path_components - 1);
                        }

                        // re-seek to the place in the image we need to be in
                        read_inode_num = 0;
                        free(filename);
                        filename = NULL;
                        filename_len = 0;
                        uint_bytes_remaining = 4;
                    }
                }
                // reading characters of the filename
                else
                {
                    // get character
                    char c = fgetc(image);
                    // comma delimiter means next is the uint
                    if (c == ',')
                    {
                        filename = realloc(filename, filename_len + 1);
                        filename[filename_len] = '\0';
                        read_inode_num = 1;
                    }
                    // reading a character of the filename
                    else
                    {
                        filename = realloc(filename, filename_len + 1);
                        filename[filename_len] = c;
                        read_inode_num = 0;
                        filename_len += 1;
                    }
                    total_bytes_read += 1;
                }
            }
        }

        // cannot find the next component in this subdirectory, error
        return 0;
    }
}

// do cat operation
int lfs_cat(char *file_path, char *image_path)
{
    // open image
    FILE *image = fopen(image_path, "rb");

    // allocate max size list for split path
    char **split_path = malloc(sizeof(char *) * strlen(file_path));
    uint num_path_components = 0;

    // split the path
    split_path[num_path_components++] = strtok(file_path, "/");
    if (split_path[0] == NULL)
    {
        free(split_path);
        fclose(image);
        fprintf(stderr, "parse_lfs error: Failed to find file.\n");
        return 1;
    }
    while ((split_path[num_path_components] = strtok(NULL, "/")))
    {
        num_path_components++;
    }

    // resize to shrink
    split_path = realloc(split_path, sizeof(char *) * num_path_components);

    // translate and parse out . and ..
    int translated_length = 0;
    for (uint i = 0; i < num_path_components; i++)
    {
        // equivalent to doing nothing
        if (strcmp(split_path[i], ".") == 0)
        {
        }

        // undo the previous component
        else if (strcmp(split_path[i], "..") == 0)
        {
            // if there is something to undo then undo it
            if (translated_length > 0)
            {
                translated_length--;
            }
        }

        // regular component
        else
        {
            split_path[translated_length++] = split_path[i];
        }
    }

    // set new length
    num_path_components = translated_length;

    // calculate the inode number
    uint file_inode_num = cat_traverse_system(image, 0, split_path, num_path_components);

    // free allocations
    free(split_path);

    // error happened
    if (file_inode_num == 0)
    {
        fclose(image);
        fprintf(stderr, "parse_lfs error: Failed to find file.\n");
        return 1;
    }

    // grab and print data
    uint remaining_size = get_inode(file_inode_num).size;
    for (uint i = 0; i < get_inode(file_inode_num).num_direct_blocks; i++)
    {
        // seek to the data block
        fseek(image, get_inode(file_inode_num).block_offsets[i].direct_block_disk_offset, SEEK_SET);

        uint bytes_to_read;
        // full block of data
        if (i != get_inode(file_inode_num).num_direct_blocks - 1)
        {
            bytes_to_read = DATA_BLOCK_SIZE;

            // subtract current block size from the remaining
            remaining_size -= DATA_BLOCK_SIZE;
        }
        // final block/one block of data
        else
        {
            bytes_to_read = remaining_size;
        }

        uint total_bytes_read = 0;
        // print byte by byte
        while (total_bytes_read != bytes_to_read)
        {
            // get character
            char c = fgetc(image);
            printf("%c", c);
            total_bytes_read += 1;
        }
    }

    // close image
    fclose(image);

    return 0;
}

int main(int argc, char **argv)
{
    // return value
    int ret_val = 0;

    // first arg check
    if (argc < 2)
    {
        fprintf(stderr, "parse_lfs needs an operation\n"); // might need a different error message
        return -1;
    }

    // operation (ls or cat)
    char *operation = argv[1];

    // operation is ls
    if (strcmp("ls", operation) == 0)
    {
        // ls needs 3 args
        if (argc != 3)
        {
            fprintf(stderr, "ls must have exactly 3 arguments\n"); // might need a different error message
            return -1;
        }

        // arg info
        char *image_path = argv[2];

        // break down the file system
        read_system(image_path);

        // do operation
        lfs_ls(image_path);
    }

    // operation is cat
    else if (strcmp("cat", operation) == 0)
    {
        // cat needs 4 args
        if (argc != 4)
        {
            fprintf(stderr, "cat must have exactly 4 arguments\n"); // might need a different error message
            return -1;
        }

        // arg info
        char *file_path = argv[2];
        char *image_path = argv[3];

        // break down the file system
        read_system(image_path);

        // do operation
        ret_val = lfs_cat(file_path, image_path);
    }

    // invalid operation
    else
    {
        fprintf(stderr, "operation must be ls or cat\n"); // might need a different error message
        return -1;
    }

    // free allocations
    for (uint i = 0; i < imap.num_entries; i++)
    {
        free(inodes[i].block_offsets);
    }
    free(inodes);
    free(imap.entries);
    free(checkpoint_region.entries);
    return ret_val;
}