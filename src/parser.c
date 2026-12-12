/*
 * This file is part of Izumi.
 *
 * Izumi is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
 * version.
 *
 * Izumi is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
 * details.
 *
 * You should have received a copy of the GNU General Public License along with
 * Izumi. If not, see <https://www.gnu.org/licenses/>.
 */

#include <stdint.h>
#include <inttypes.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <zlib.h>

#include <izumi/parser.h>

#include <assert.h>
#include "allocation.h"

static void invalid_command(void) {
    fprintf(stderr, "Error: Invalid or out-of-range command argument\n");
    exit(1);
}

static const char *arguments(const char *line, const char *command) {
    size_t length = strlen(command);
    if (strncmp(line, command, length) != 0 ||
        (line[length] != '\t' && line[length] != ' '))
        return NULL;
    return line + length;
}

static uint64_t number(const char **cursor) {
    const char *start = *cursor;
    if (start == NULL) return 0;
    while (*start == '\t' || *start == ' ') ++start;
    *cursor = NULL;
    if (!isdigit((unsigned char)*start)) return 0;
    errno = 0;
    char *end;
    uintmax_t value = strtoumax(start, &end, 10);
    if (errno == ERANGE || value > UINT64_MAX ||
        (*end != '\0' && !strchr(" \t\r\n", *end)))
        return 0;
    *cursor = end;
    return (uint64_t)value;
}

static bool end_command(const char *cursor) {
    return cursor != NULL && cursor[strspn(cursor, " \t\r\n")] == '\0';
}

static const char *stage_text(const char *cursor, size_t *length) {
    if (cursor == NULL || (*cursor != '\t' && *cursor != ' ')) return NULL;
    cursor += strspn(cursor, " \t");
    *length = strcspn(cursor, "\r\n");
    return *length == 0 ? NULL : cursor;
}

int integer_length(u_int64_t number) {
    int length = 0;

    do {
        number /= 10;
        length++;
    } while (number > 0);

    return length;
}

static bool parse_cycle_set(uint64_t *cycle, const char *line) {
    const char *cursor = arguments(line, "C=");
    uint64_t new_cycle = number(&cursor);
    if (!end_command(cursor)) return false;
    *cycle = new_cycle;
    return true;
}

static bool parse_cycle_increment(uint64_t *cycle, const char *line) {
    const char *cursor = arguments(line, "C");
    uint64_t qtty_cycles = number(&cursor);
    if (!end_command(cursor) || qtty_cycles > UINT64_MAX - *cycle) return false;
    *cycle += qtty_cycles;
    return true;
}

static bool parse_instruction(InstructionTableArray *tables_array, const char *line) {
    const char *cursor = arguments(line, "I");
    uint64_t id_file = number(&cursor);
    (void)number(&cursor); // Simulator ID.
    (void)number(&cursor); // Thread ID.
    if (!end_command(cursor)) return false;

    // Create a new instruction. Sparse core IDs can skip several tables or
    // arrive out of order; get_instruction() grows the array safely.
    Instruction instr_new;
    init_Instruction(&instr_new);

    Instruction *instr = get_instruction(tables_array, id_file);
    if (instr->valid)
        free_Instruction(instr);
    *instr = instr_new;
    return true;
}

static Instruction *existing_instruction(InstructionTableArray *array, uint64_t id) {
    if (array->tables == NULL || id/256 >= array->qtty_tables ||
        array->tables[id/256] == NULL ||
        !array->tables[id/256]->content[id%256].valid)
        return NULL;
    return &array->tables[id/256]->content[id%256];
}

static bool parse_label(InstructionTableArray *tables_array, const char *line) {
    const uint8_t LABEL_TYPE_SIDEBAR = 0;

    const char *cursor = arguments(line, "L");
    uint64_t id = number(&cursor);
    uint64_t type = number(&cursor);
    if (cursor == NULL || type > UINT32_MAX || (*cursor != '\t' && *cursor != ' '))
        return false;

    // We can only handle sidebar labels, so we skip other types
    if (type != LABEL_TYPE_SIDEBAR) return true;

    // Get instruction and label pointers
    Instruction *instruct = existing_instruction(tables_array, id);
    if (instruct == NULL || instruct->finished) return false;
    const char *label = cursor + 1;

    // Optimistically parse as a commit log entry
    uint64_t address;
    int disassembly_start = 0; // if misspredicted, disassembly == label

    // sscanf("{address}: {disassembly...}")
    // The %n conversion does not add to sscanf's assignment count, so check
    // disassembly_start to require the ':' separator. Labels without it (for
    // example the CVFPU trace labels) have no instruction address.
    if (instruct->instruction == NULL && strncmp(label, "0x", 2) == 0 &&
        sscanf(label, "%" SCNx64 ": %n", &address, &disassembly_start) == 1
        && disassembly_start != 0) {
        // Instruction address is known, write it
        instruct->mem_addr = izumi_malloc(19);

        // Standarize to fully padded addresses
        snprintf(instruct->mem_addr, 19, "0x%016" PRIx64, address);
    }

    // Copy the disassembly (or full label)
    const char *disassembly = label + disassembly_start;
    size_t len = strlen(disassembly);
    if (len > 0 && disassembly[len - 1] == '\n') --len;
    if (len > 0 && disassembly[len - 1] == '\r') --len;
    size_t old_len = instruct->instruction ? strlen(instruct->instruction) : 0;
    if (len >= SIZE_MAX - old_len) return false;
    instruct->instruction = izumi_realloc(instruct->instruction, old_len + len + 1);
    memcpy(instruct->instruction + old_len, disassembly, len);
    instruct->instruction[old_len + len] = '\0';
    return true;
}

static bool parse_stage(InstructionTableArray *tables_array, uint64_t cycle,
                        const char *line) {
    const char *cursor = arguments(line, "S");
    uint64_t instr_id = number(&cursor);
    uint64_t stage_id = number(&cursor);
    size_t name_length;
    const char *stage_name = stage_text(cursor, &name_length);
    if (stage_name == NULL) return false;

    // Get the instruction
    Instruction *instr = existing_instruction(tables_array, instr_id);
    if (instr == NULL || instr->finished) return false;

    // A new stage implicitly ends the previous stage on this lane only.
    // Stages on other lanes continue independently (e.g. pipeline + stalls).
    for (uint64_t i = 0; i < instr->qtty_stages; ++i) {
        Stage *previous = &instr->stages[i];
        if (previous->open && previous->lane == stage_id) {
            if (cycle < previous->cycle) return false;
            previous->duration = cycle - previous->cycle;
            previous->open = false;
        }
    }

    // Resize the stages array if necessary
    if (instr->qtty_stages % 10 == 0) {
        if (instr->qtty_stages > SIZE_MAX / sizeof(Stage) - 10) return false;
        instr->stages = izumi_realloc(instr->stages, (instr->qtty_stages + 10) * sizeof(Stage));
    }

    Stage *stage = &instr->stages[instr->qtty_stages];
    instr->qtty_stages++;

    stage->name = izumi_malloc(name_length + 1);
    memcpy(stage->name, stage_name, name_length);
    stage->name[name_length] = '\0';
    stage->cycle = cycle;
    stage->lane = stage_id;
    stage->source = 0;
    stage->open = true;
    stage ->duration = 0;
    return true;
}

static bool parse_stage_end(InstructionTableArray *tables_array, uint64_t cycle,
                            const char *line) {
    const char *cursor = arguments(line, "E");
    uint64_t instr_id = number(&cursor);
    uint64_t stage_id = number(&cursor);
    size_t name_length;
    const char *stage_name = stage_text(cursor, &name_length);
    if (stage_name == NULL) return false;

    // Get the instruction
    Instruction *instr = existing_instruction(tables_array, instr_id);
    if (instr == NULL || instr->finished) return false;

    // E refers to a stage on this exact lane. Never close a same-named stage
    // on a different lane, or modify a stage that was explicitly closed.
    Stage *stage = NULL;

    for (uint64_t i = instr->qtty_stages; i > 0; i--) {
        Stage *candidate = &instr->stages[i - 1];
        if (candidate->open && candidate->lane == stage_id &&
            strlen(candidate->name) == name_length &&
            memcmp(candidate->name, stage_name, name_length) == 0) {
            stage = candidate;
            break;
        }
    }

    if (stage != NULL) {
        if (cycle < stage->cycle) return false;
        stage->duration = cycle - stage->cycle;
        stage->open = false;
    }

    return true;
}

static bool parse_retirement(InstructionTableArray *tables_array, uint64_t cycle,
                             const char *line) {
    const char *cursor = arguments(line, "R");
    uint64_t instr_id = number(&cursor);
    (void)number(&cursor); // Retirement ID.
    uint64_t type = number(&cursor);
    if (!end_command(cursor) || type > 1) return false;


    // Get the instruction
    Instruction *instr = existing_instruction(tables_array, instr_id);
    if (instr == NULL) return false;

    if (!instr->finished) {
        // Retirement/flush ends every still-open lane. Explicit E boundaries
        // must not be extended to retirement, including zero-duration stages.
        for (uint64_t i = 0; i < instr->qtty_stages; ++i) {
            Stage *stage = &instr->stages[i];
            if (stage->open) {
                if (cycle < stage->cycle) return false;
                stage->duration = cycle - stage->cycle;
                stage->open = false;
            }
        }
        instr->finished = true;
        instr->flushed = (type == 1);
    }
    return true;
}

void cycle_set(uint64_t *cycle, char *line) {
    if (!parse_cycle_set(cycle, line)) invalid_command();
}

void cycle_increment(uint64_t *cycle, char *line) {
    if (!parse_cycle_increment(cycle, line)) invalid_command();
}

void new_instruction(InstructionTableArray *array, char *line) {
    if (!parse_instruction(array, line)) invalid_command();
}

void line_of_data(InstructionTableArray *array, char *line) {
    if (!parse_label(array, line)) invalid_command();
}

void new_stage(InstructionTableArray *array, uint64_t cycle, char *line) {
    if (!parse_stage(array, cycle, line)) invalid_command();
}

void end_stage(InstructionTableArray *array, uint64_t cycle, char *line) {
    if (!parse_stage_end(array, cycle, line)) invalid_command();
}

void retire_instruction(InstructionTableArray *array, uint64_t cycle, char *line) {
    if (!parse_retirement(array, cycle, line)) invalid_command();
}

static bool parse_line(InstructionTableArray *array, uint64_t *cycle,
                       const char *line, size_t length) {
    if (memchr(line, '\0', length) != NULL) return false;
    if (strspn(line, " \t\r\n") == length) return true;
    if (length < 2) return false;

    switch (line[0]) {
        case 'C':
            if (line[1] == '=') {
                uint64_t previous = *cycle;
                return parse_cycle_set(cycle, line) && *cycle >= previous;
            }
            return parse_cycle_increment(cycle, line);
        case 'I': return parse_instruction(array, line);
        case 'L': return parse_label(array, line);
        case 'S': return parse_stage(array, *cycle, line);
        case 'E': return parse_stage_end(array, *cycle, line);
        case 'R': return parse_retirement(array, *cycle, line);
        default: return true;
    }
}

bool try_parse_file(const char *file_name, InstructionTableArray *result) {
    // zlib detects gzip from the header and passes plain input through.
    gzFile file = gzopen(file_name, "rb");
    if (file == NULL) return false;

    InstructionTableArray array;
    init_InstructionTableArray(&array);
    uint64_t cycle = 0;
    char buffer[32768];
    char *line = NULL;
    size_t length = 0, capacity = 0;
    int bytes;
    bool ok = true;

    while (ok && (bytes = gzread(file, buffer, sizeof(buffer))) > 0) {
        const char *end = buffer + bytes;
        for (const char *start = buffer; ok && start < end;) {
            const char *newline = memchr(start, '\n', end - start);
            const char *next = newline != NULL ? newline + 1 : end;
            size_t chunk = next - start;
            if (chunk >= SIZE_MAX - length) {
                ok = false;
                break;
            }
            size_t needed = length + chunk + 1;
            if (needed > capacity) {
                size_t doubled = capacity > SIZE_MAX/2 ? SIZE_MAX : 2*capacity;
                capacity = needed > doubled ? needed : doubled;
                line = izumi_realloc(line, capacity);
            }
            memcpy(line + length, start, chunk);
            length += chunk;
            if (newline != NULL) {
                line[length] = '\0';
                ok = parse_line(&array, &cycle, line, length);
                length = 0;
            }
            start = next;
        }
    }

    int error;
    gzerror(file, &error);
    int close_status = gzclose(file);
    ok = ok && error == Z_OK && close_status == Z_OK;
    if (ok && length != 0) {
        line[length] = '\0';
        ok = parse_line(&array, &cycle, line, length);
    }

    free(line);
    if (!ok) {
        free_InstructionTableArray(&array);
        return false;
    }
    *result = array;
    return true;
}

InstructionTableArray parse_file(const char *file_name) {
    InstructionTableArray array;
    if (!try_parse_file(file_name, &array)) {
        fprintf(stderr, "Error: Could not read instruction trace %s\n", file_name);
        exit(EXIT_FAILURE);
    }
    return array;
}
