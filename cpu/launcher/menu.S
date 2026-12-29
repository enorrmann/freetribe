@----------------------------------------------------------------------
@
@                     This file is part of Freetribe
@
@                https://github.com/bangcorrupt/freetribe
@
@                                License
@
@                   GNU AFFERO GENERAL PUBLIC LICENSE
@                      Version 3, 19 November 2007
@
@                           AGPL-3.0-or-later
@
@  Freetribe is free software: you can redistribute it and/or modify it
@ under the terms of the GNU Affero General Public License as published by
@    the Free Software Foundation, either version 3 of the License, or
@                   (at your option) any later version.
@
@     Freetribe is distributed in the hope that it will be useful,
@      but WITHOUT ANY WARRANTY; without even the implied warranty
@        of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
@          See the GNU General Public License for more details.
@
@   You should have received a copy of the GNU General Public License
@ along with this program. If not, see <https://www.gnu.org/licenses/>.
@
@                       Copyright bangcorrupt 2023
@

@
@ One more option at the end of DATA UTILITY in hacktribe, which starts the
@ program that is stored next to this code: the list of those in the card.
@
@ That page keeps the number of the option in use, from 0 to 13, and numbers
@ up to 39 for the steps that follow. This adds 40, the option, and 41, its
@ confirmation. Six entries of the table of the page point here instead of to
@ the functions of hacktribe, and one instruction of the function that draws
@ it. Anything that is not about the new option goes on to hacktribe.
@
@ Table at the start is read by tools/package.py.
@

        .set  OPTION, 40
        .set  CONFIRM, 41
        .set  FIRST, 0
        .set  LAST, 13
        .set  LAST_POSITION, 13         @ Of the bar that shows where it is.
        .set  POSITIONS, 14
        .set  IMPORT, 2                 @ One of those allowed while playing.

@ Fields of the page.
        .set  NUMBER, 32                @ word
        .set  STOPPED, 37               @ byte, sequencer is not playing
        .set  TEXT, 40                  @ word, pointer
        .set  BAR, 44                   @ word, pointer

@ hacktribe, dev branch.
        .set  PAGE_DESTROY, 0xC0062528
        .set  PAGE_DELETE, 0xC00626D4
        .set  PAGE_EXIT, 0xC0061F2C
        .set  PAGE_PREVIOUS, 0xC00623C0
        .set  PAGE_NEXT, 0xC0062448
        .set  PAGE_ENTER, 0xC0062724
        .set  PAGE_DRAW, 0xC0061988
        .set  DRAW_IMPORT, 0xC0061AFC
        .set  DRAW_TITLE, 0xC0061AE8    @ title in r1, then "press [ Enter ]"
        .set  DRAW_QUESTION, 0xC0061EA0 @ second line in r1
        .set  DRAW_END, 0xC0061EA4
        .set  TEXT_BOTTOM, 0xC0085888
        .set  BAR_SET, 0xC008A8A8
        .set  ARE_YOU_SURE, 0xC00A5A8B
        .set  INVALID_DATA, 0xC00A5CCC

        .set  LAUNCHER, 0xC01A2100

        .text
        .code 32
        .global start

start:
        .ascii "FTM1"
        .word (hooks_end - hooks) / 12
hooks:                                  @ where, what it has now, what to put.
                                        @ Odd: a branch to that address.
        .word 0xC00E31F8, PAGE_DESTROY, destroy
        .word 0xC00E31FC, PAGE_DELETE, delete
        .word 0xC00E3200, PAGE_EXIT, exit
        .word 0xC00E3208, PAGE_PREVIOUS, previous
        .word 0xC00E320C, PAGE_NEXT, next
        .word 0xC00E3210, PAGE_ENTER, enter
        .word 0xC0061A30, 0xEA00011B, draw + 1
hooks_end:

@ All of these receive the page in r0, and can change r0 to r3.

next:
        LDR   r3, [r0, #NUMBER]
        CMP   r3, #CONFIRM
        BXEQ  lr
        LDRB  r2, [r0, #STOPPED]
        CMP   r2, #0
        BEQ   PAGE_NEXT
        CMP   r3, #LAST
        MOVEQ r3, #OPTION
        BEQ   show
        CMP   r3, #OPTION
        MOVEQ r3, #FIRST
        BEQ   show
        B     PAGE_NEXT

previous:
        LDR   r3, [r0, #NUMBER]
        CMP   r3, #CONFIRM
        BXEQ  lr
        LDRB  r2, [r0, #STOPPED]
        CMP   r2, #0
        BEQ   PAGE_PREVIOUS
        CMP   r3, #FIRST
        MOVEQ r3, #OPTION
        BEQ   show
        CMP   r3, #OPTION
        MOVEQ r3, #LAST
        BEQ   show
        B     PAGE_PREVIOUS

exit:
        LDR   r3, [r0, #NUMBER]
        CMP   r3, #CONFIRM
        MOVEQ r3, #OPTION
        BEQ   show
        B     PAGE_EXIT

show:
        STR   r3, [r0, #NUMBER]
        B     PAGE_DRAW

@ The number is kept for the next time that the page opens. It must not open
@ with the question.
destroy:
        LDR   r3, [r0, #NUMBER]
        CMP   r3, #CONFIRM
        MOVEQ r3, #OPTION
        STREQ r3, [r0, #NUMBER]
        B     PAGE_DESTROY

delete:
        LDR   r3, [r0, #NUMBER]
        CMP   r3, #CONFIRM
        MOVEQ r3, #OPTION
        STREQ r3, [r0, #NUMBER]
        B     PAGE_DELETE

enter:
        LDR   r3, [r0, #NUMBER]
        CMP   r3, #OPTION
        MOVEQ r3, #CONFIRM
        BEQ   show
        CMP   r3, #CONFIRM
        BNE   PAGE_ENTER

        STMFD sp!, {r4, lr}
        MOV   r4, r0

        LDR   r3, =LAUNCHER
        LDR   r2, [r3, #4]
        LDR   r1, =0x314C5446           @ "FTL1"
        CMP   r2, r1
        MOVEQ lr, pc
        BXEQ  r3

@ It only returns if the program is damaged, and then nothing has changed.
        MOV   r3, #OPTION
        STR   r3, [r4, #NUMBER]
        MOV   r0, r4
        BL    PAGE_DRAW
        LDR   r0, [r4, #TEXT]
        LDR   r1, =INVALID_DATA
        BL    TEXT_BOTTOM
        LDMFD sp!, {r4, pc}

@ In the middle of the function that draws: page in r4, number in r3, and the
@ text is already empty.
draw:
        CMP   r3, #CONFIRM
        LDREQ r0, [r4, #TEXT]
        LDREQ r1, =ARE_YOU_SURE
        BEQ   DRAW_QUESTION
        CMP   r3, #OPTION
        BNE   DRAW_END

        LDRB  r2, [r4, #STOPPED]
        CMP   r2, #0
        MOVEQ r3, #IMPORT
        STREQ r3, [r4, #NUMBER]
        BEQ   DRAW_IMPORT

        LDR   r0, [r4, #BAR]
        MOV   r1, #LAST_POSITION
        MOV   r2, #POSITIONS
        BL    BAR_SET
        LDR   r0, [r4, #TEXT]
        ADR   r1, title
        B     DRAW_TITLE

title:
        .asciz "FREETRIBE APPS"

        .align 2
        .ltorg
