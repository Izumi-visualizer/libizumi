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

#ifndef PARSER_H
#define PARSER_H

#include <izumi/data_structs.h>

/** @file parser.h
 *
 * Dump parsing functions.
 */
 
 /** Set the cycle count based on the input line.
  *
  * @param cycle The current cycle count.
  * @param line The input line.
  */
 void cycle_set(uint64_t *cycle, char* line);

/** Increment the cycle count based on the input line.
 *
 * @param cycle The current cycle count.
 * @param line The input line.
 */
void cycle_increment(uint64_t *cycle, char *line);

/** Add an instruction to the tables array.
 *
 * @param tables_array The array of tables.
 * @param line The input line.
 */
void new_instruction(InstructionTableArray *tables_array, char *line);

/** Set the data of the instruction in the tables array.
 *
 * @param tables_array The array of tables.
 * @param line The input line.
 */
void line_of_data(InstructionTableArray *tables_array, char *line);

/** Add a new stage to the instruction in the tables array.
 *
 * @param tables_array The array of tables.
 * @param cycle The current cycle count.
 * @param line The input line.
 */
void new_stage(InstructionTableArray *tables_array, uint64_t cycle, char *line);

/** End the stage of the instruction in the tables array.
 *
 * @param tables_array The array of tables.
 * @param cycle The current cycle count.
 * @param line The input line.
 */
void end_stage(InstructionTableArray *tables_array, uint64_t cycle, char *line);

/** Retire the instruction in the tables array.
 *
 * @param tables_array The array of tables.
 * @param cycle The current cycle count.
 * @param line The input line.
 */
void retire_instruction(InstructionTableArray *tables_array, uint64_t cycle, char *line);

/** Parse a plain or gzip-compressed trace and return its instruction tables.
 * File-open errors, malformed supported commands and references to instructions
 * not yet registered by I report a diagnostic and exit with status 1.
 * Numeric fields must be unsigned decimal integers within uint64_t range.
 * Cycle overflow, decreasing file cycles and embedded NUL bytes are rejected.
 * Stages and sidebar labels cannot be added after retirement or flush.
 *
 * @param file_name The name of the file.
 * @return An InstructionTableArray with the parsed data.
 */
InstructionTableArray parse_file(const char *file_name);

/** Parse a plain or gzip-compressed trace without exiting on input errors.
 * The gzip header is detected independently of the filename.
 *
 * @param file_name The path to the trace.
 * @param result Receives the caller-owned tables on success; unchanged on
 * failure. Pass an uninitialized or empty result; existing tables are not freed.
 * @return True on success, false on open, read, decompression or parse error.
 */
bool try_parse_file(const char *file_name, InstructionTableArray *result);

#endif
