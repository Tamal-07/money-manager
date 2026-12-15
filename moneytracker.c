/*
 * ====================================================================
 *   MONEY TRACKER
 *   A friendly personal finance program written in C.
 * ====================================================================
 *
 *   What it can do:
 *     - Record money you earn (income) and money you spend (expenses)
 *     - Sort your spending into categories like "food" or "rent"
 *     - Let you set a monthly budget for each category
 *     - Warn you when you are close to (or over) a budget
 *     - Show a monthly report with simple, useful advice
 *     - Remember everything between runs by saving to text files
 *
 *   Build it:  gcc -Wall -Wextra -o money_tracker money_tracker.c
 *   Run it:    ./money_tracker
 *
 *   ONE BIG IDEA: we never store money as a decimal number.
 *   We store it as whole cents (or paise), so 250.75 becomes 25075.
 *   Decimal numbers inside a computer are slightly inexact, and money
 *   must always add up perfectly.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>


/* ====================================================================
 *  SETTINGS - change these to customise the program
 * ==================================================================== */

#define TRANSACTIONS_FILE       "transactions.txt"
#define BUDGETS_FILE            "budgets.txt"

#define MAX_CATEGORIES          64
#define CATEGORY_NAME_SIZE      24
#define NOTE_SIZE               64

#define BUDGET_WARNING_PERCENT  80   /* warn when this much budget is used */
#define GOOD_SAVINGS_PERCENT    20   /* the classic "save 20%" goal        */


/* ====================================================================
 *  THE DATA WE KEEP TRACK OF
 * ==================================================================== */

// One income or expense entry.
typedef struct {
    int id;                          /* unique number, used for deleting */
    int year, month, day;
    int is_income;                   /* 1 = income, 0 = expense          */
    long long amount_in_cents;
    char category[CATEGORY_NAME_SIZE];
    char note[NOTE_SIZE];
} Transaction;

// A monthly spending limit for one category.
typedef struct {
    char category[CATEGORY_NAME_SIZE];
    long long monthly_limit_in_cents;
} Budget;

// Used by the report: how much was spent in one category.
typedef struct {
    char category[CATEGORY_NAME_SIZE];
    long long spent_in_cents;
} CategoryTotal;

// All transactions live in one growing list in memory.
static Transaction *all_transactions = NULL;
static int transaction_count    = 0;   /* how many we have            */
static int transaction_capacity = 0;   /* how many fit before growing */
static int next_transaction_id  = 1;

static Budget budgets[MAX_CATEGORIES];
static int budget_count = 0;


/* ====================================================================
 *  SMALL HELPERS
 * ==================================================================== */

// Turns 25075 into the text "250.75".
static char *format_money(long long cents) {
    // Several buffers, so we can use format_money() more than once
    // inside a single printf without the results overwriting each other.
    static char buffers[6][32];
    static int which = 0;
    which = (which + 1) % 6;
    char *text = buffers[which];

    long long absolute = cents < 0 ? -cents : cents;
    snprintf(text, 32, "%s%lld.%02lld",
             cents < 0 ? "-" : "", absolute / 100, absolute % 100);
    return text;
}

// Shows a question and reads one line of typing. Returns 0 if input ended.
static int ask_user(const char *question, char *answer, size_t answer_size) {
    printf("%s", question);
    fflush(stdout);

    if (fgets(answer, (int)answer_size, stdin) == NULL) {
        return 0;
    }
    answer[strcspn(answer, "\r\n")] = '\0';   /* remove the Enter key */
    return 1;
}

// Copies text safely: never writes past the end of the destination.
static void copy_text(char *destination, size_t size, const char *source) {
    strncpy(destination, source, size - 1);
    destination[size - 1] = '\0';
}

// Our files use '|' to separate fields, so we remove it from typed text.
static void remove_pipes(char *text) {
    for (; *text != '\0'; text++) {
        if (*text == '|') *text = ' ';
    }
}

// "Food" and "food" should count as the same category.
static void make_lowercase(char *text) {
    for (; *text != '\0'; text++) {
        if (*text >= 'A' && *text <= 'Z') *text += 'a' - 'A';
    }
}

static void get_todays_date(int *year, int *month, int *day) {
    time_t now = time(NULL);
    struct tm *local = localtime(&now);
    *year  = local->tm_year + 1900;
    *month = local->tm_mon + 1;
    *day   = local->tm_mday;
}

// Turns typed text like "249.50" into 24950 cents. Returns 0 if invalid.
static int text_to_cents(const char *text, long long *cents) {
    char *where_it_stopped;
    double amount = strtod(text, &where_it_stopped);

    int nothing_was_read    = (where_it_stopped == text);
    int junk_after_number   = (*where_it_stopped != '\0');
    if (nothing_was_read || junk_after_number) return 0;

    if (amount <= 0 || amount > 1e12) return 0;

    *cents = (long long)(amount * 100.0 + 0.5);   /* +0.5 rounds properly */
    return 1;
}

static int is_valid_date(int year, int month, int day) {
    return year >= 2000 && year <= 2100
        && month >= 1   && month <= 12
        && day >= 1     && day <= 31;
}

// What percent is "part" of "whole"? Safe even when whole is zero.
static int percent_of(long long part, long long whole) {
    if (whole <= 0) return 0;
    return (int)(part * 100 / whole);
}

// Used by qsort so the list shows oldest first.
static int compare_by_date(const void *first, const void *second) {
    const Transaction *a = first;
    const Transaction *b = second;

    int date_a = a->year * 10000 + a->month * 100 + a->day;
    int date_b = b->year * 10000 + b->month * 100 + b->day;

    if (date_a != date_b) return date_a - date_b;
    return a->id - b->id;
}


/* ====================================================================
 *  SAVING AND LOADING
 * ==================================================================== */

// Adds one transaction to the in-memory list, growing the list if full.
static void remember_transaction(Transaction t) {
    if (transaction_count == transaction_capacity) {
        transaction_capacity = transaction_capacity ? transaction_capacity * 2 : 64;

        Transaction *bigger = realloc(all_transactions,
                                      transaction_capacity * sizeof(Transaction));
        if (bigger == NULL) {
            fprintf(stderr, "Sorry, the computer ran out of memory.\n");
            exit(1);
        }
        all_transactions = bigger;
    }
    all_transactions[transaction_count] = t;
    transaction_count++;
}

// Writes everything to disk. We call this after every change.
static void save_everything(void) {
    FILE *file = fopen(TRANSACTIONS_FILE, "w");
    if (file == NULL) {
        perror("Could not save transactions");
        return;
    }
    for (int i = 0; i < transaction_count; i++) {
        Transaction *t = &all_transactions[i];
        fprintf(file, "%d|%d-%d-%d|%d|%lld|%s|%s\n",
                t->id, t->year, t->month, t->day, t->is_income,
                t->amount_in_cents, t->category, t->note);
    }
    fclose(file);

    file = fopen(BUDGETS_FILE, "w");
    if (file == NULL) {
        perror("Could not save budgets");
        return;
    }
    for (int i = 0; i < budget_count; i++) {
        fprintf(file, "%s|%lld\n",
                budgets[i].category, budgets[i].monthly_limit_in_cents);
    }
    fclose(file);
}

// Reads the saved files (if they exist) when the program starts.
static void load_everything(void) {
    char line[256];

    FILE *file = fopen(TRANSACTIONS_FILE, "r");
    if (file != NULL) {
        while (fgets(line, sizeof line, file) != NULL) {
            Transaction t;
            memset(&t, 0, sizeof t);

            int fields_read = sscanf(line, "%d|%d-%d-%d|%d|%lld|%23[^|]|%63[^\n]",
                                     &t.id, &t.year, &t.month, &t.day,
                                     &t.is_income, &t.amount_in_cents,
                                     t.category, t.note);

            if (fields_read >= 7) {            /* the note may be empty */
                remember_transaction(t);
                if (t.id >= next_transaction_id) {
                    next_transaction_id = t.id + 1;
                }
            }
        }
        fclose(file);
    }

    file = fopen(BUDGETS_FILE, "r");
    if (file != NULL) {
        while (fgets(line, sizeof line, file) != NULL && budget_count < MAX_CATEGORIES) {
            Budget b;
            if (sscanf(line, "%23[^|]|%lld", b.category,
                       &b.monthly_limit_in_cents) == 2) {
                budgets[budget_count] = b;
                budget_count++;
            }
        }
        fclose(file);
    }
}


/* ====================================================================
 *  BUDGET LOGIC
 * ==================================================================== */

// Returns the budget for a category, or NULL if there isn't one.
static Budget *find_budget(const char *category) {
    for (int i = 0; i < budget_count; i++) {
        if (strcmp(budgets[i].category, category) == 0) {
            return &budgets[i];
        }
    }
    return NULL;
}

// Adds up everything spent on one category in one month.
static long long total_spent_on(const char *category, int year, int month) {
    long long total = 0;

    for (int i = 0; i < transaction_count; i++) {
        Transaction *t = &all_transactions[i];

        int is_expense   = !t->is_income;
        int same_month   = (t->year == year && t->month == month);
        int same_category = (strcmp(t->category, category) == 0);

        if (is_expense && same_month && same_category) {
            total += t->amount_in_cents;
        }
    }
    return total;
}

// Prints a warning if this category is close to, or over, its budget.
static void warn_if_near_budget(const char *category, int year, int month) {
    Budget *budget = find_budget(category);
    if (budget == NULL) return;                    /* no budget, no warning */

    long long spent = total_spent_on(category, year, month);
    int percent_used = percent_of(spent, budget->monthly_limit_in_cents);

    if (spent > budget->monthly_limit_in_cents) {
        printf("  !! OVER BUDGET for '%s': spent %s of %s (%d%%)\n",
               category, format_money(spent),
               format_money(budget->monthly_limit_in_cents), percent_used);
    } else if (percent_used >= BUDGET_WARNING_PERCENT) {
        printf("  !  Careful: '%s' is at %d%% of its budget (%s of %s)\n",
               category, percent_used, format_money(spent),
               format_money(budget->monthly_limit_in_cents));
    }
}


/* ====================================================================
 *  MENU ACTION 1: ADD A TRANSACTION
 * ==================================================================== */

static int ask_if_income(void) {
    char answer[32];
    ask_user("Is this an (e)xpense or (i)ncome? [e]: ", answer, sizeof answer);
    return (answer[0] == 'i' || answer[0] == 'I');
}

// Keeps asking until the person types a sensible amount.
static long long ask_for_amount(void) {
    char answer[64];
    long long cents;

    while (1) {
        ask_user("Amount: ", answer, sizeof answer);
        if (text_to_cents(answer, &cents)) return cents;
        printf("  Please enter a positive number, like 249.50\n");
    }
}

static void ask_for_category(Transaction *t) {
    char answer[128];

    if (t->is_income) {
        ask_user("Source (salary, freelance...): ", answer, sizeof answer);
    } else {
        ask_user("Category (food, rent, transport...): ", answer, sizeof answer);
    }

    if (answer[0] == '\0') copy_text(answer, sizeof answer, "general");

    remove_pipes(answer);
    make_lowercase(answer);
    copy_text(t->category, CATEGORY_NAME_SIZE, answer);
}

static void ask_for_note(Transaction *t) {
    char answer[128];
    ask_user("Note (optional): ", answer, sizeof answer);
    remove_pipes(answer);
    copy_text(t->note, NOTE_SIZE, answer);
}

// Pressing Enter without typing a date means "today".
static void ask_for_date(Transaction *t) {
    char answer[64];
    get_todays_date(&t->year, &t->month, &t->day);

    ask_user("Date as YYYY-MM-DD (Enter = today): ", answer, sizeof answer);
    if (answer[0] == '\0') return;

    int year, month, day;
    if (sscanf(answer, "%d-%d-%d", &year, &month, &day) == 3
        && is_valid_date(year, month, day)) {
        t->year = year;
        t->month = month;
        t->day = day;
    } else {
        printf("  That date didn't look right, so I used today.\n");
    }
}

static void add_transaction(void) {
    Transaction t;
    memset(&t, 0, sizeof t);

    t.is_income       = ask_if_income();
    t.amount_in_cents = ask_for_amount();
    ask_for_category(&t);
    ask_for_note(&t);
    ask_for_date(&t);
    t.id = next_transaction_id++;

    remember_transaction(t);
    save_everything();

    printf("Saved #%d: %s%s [%s]\n", t.id, t.is_income ? "+" : "-",
           format_money(t.amount_in_cents), t.category);

    if (!t.is_income) {
        warn_if_near_budget(t.category, t.year, t.month);
    }
}


/* ====================================================================
 *  MENU ACTIONS 2 AND 3: LIST AND DELETE
 * ==================================================================== */

static void show_all_transactions(void) {
    if (transaction_count == 0) {
        printf("No transactions yet. Add your first one with option 1!\n");
        return;
    }

    qsort(all_transactions, transaction_count, sizeof(Transaction), compare_by_date);

    printf("\n%-4s %-10s %-8s %12s  %-14s %s\n",
           "ID", "Date", "Type", "Amount", "Category", "Note");
    printf("---------------------------------------------------------------\n");

    for (int i = 0; i < transaction_count; i++) {
        Transaction *t = &all_transactions[i];
        printf("%-4d %04d-%02d-%02d %-8s %12s  %-14s %s\n",
               t->id, t->year, t->month, t->day,
               t->is_income ? "income" : "expense",
               format_money(t->amount_in_cents), t->category, t->note);
    }
}

static void delete_transaction(void) {
    char answer[64];
    ask_user("ID of the transaction to delete: ", answer, sizeof answer);
    int id_to_delete = atoi(answer);

    for (int i = 0; i < transaction_count; i++) {
        if (all_transactions[i].id == id_to_delete) {
            // Slide everything after it one step to the left.
            int how_many_after = transaction_count - i - 1;
            memmove(&all_transactions[i], &all_transactions[i + 1],
                    how_many_after * sizeof(Transaction));
            transaction_count--;

            save_everything();
            printf("Deleted #%d.\n", id_to_delete);
            return;
        }
    }
    printf("I couldn't find a transaction with ID %d.\n", id_to_delete);
}


/* ====================================================================
 *  MENU ACTIONS 5 AND 6: BUDGETS
 * ==================================================================== */

static void set_budget(void) {
    char category[64];
    char answer[64];
    long long limit;

    ask_user("Which category do you want to budget? ", category, sizeof category);
    remove_pipes(category);
    make_lowercase(category);
    if (category[0] == '\0') return;

    ask_user("Monthly limit: ", answer, sizeof answer);
    if (!text_to_cents(answer, &limit)) {
        printf("That wasn't a valid amount.\n");
        return;
    }

    // Update the budget if it exists, otherwise create a new one.
    Budget *budget = find_budget(category);
    if (budget == NULL) {
        if (budget_count == MAX_CATEGORIES) {
            printf("The budget list is full.\n");
            return;
        }
        budget = &budgets[budget_count];
        budget_count++;
        copy_text(budget->category, CATEGORY_NAME_SIZE, category);
    }
    budget->monthly_limit_in_cents = limit;

    save_everything();
    printf("Budget for '%s' is now %s per month.\n",
           budget->category, format_money(limit));
}

static void show_budgets(void) {
    if (budget_count == 0) {
        printf("No budgets yet. Add one with option 5!\n");
        return;
    }

    int year, month, day;
    get_todays_date(&year, &month, &day);

    printf("\n%-14s %12s %12s %8s\n", "Category", "Limit", "Spent", "Used");
    for (int i = 0; i < budget_count; i++) {
        long long spent = total_spent_on(budgets[i].category, year, month);
        printf("%-14s %12s %12s %7d%%\n",
               budgets[i].category,
               format_money(budgets[i].monthly_limit_in_cents),
               format_money(spent),
               percent_of(spent, budgets[i].monthly_limit_in_cents));
    }
}


/* ====================================================================
 *  MENU ACTION 4: MONTHLY REPORT
 * ==================================================================== */

// Asks which month to report on. Enter means "this month".
static void ask_which_month(int *year, int *month) {
    char answer[64];
    int day;
    get_todays_date(year, month, &day);

    ask_user("Month as YYYY-MM (Enter = this month): ", answer, sizeof answer);
    if (answer[0] == '\0') return;

    int typed_year, typed_month;
    if (sscanf(answer, "%d-%d", &typed_year, &typed_month) == 2
        && is_valid_date(typed_year, typed_month, 1)) {
        *year = typed_year;
        *month = typed_month;
    } else {
        printf("  That didn't look right, so I used the current month.\n");
    }
}

// Adds an amount to a category's running total (creating it if new).
static void add_to_category_total(CategoryTotal totals[], int *count,
                                  const char *category, long long amount) {
    for (int i = 0; i < *count; i++) {
        if (strcmp(totals[i].category, category) == 0) {
            totals[i].spent_in_cents += amount;
            return;
        }
    }
    if (*count < MAX_CATEGORIES) {
        copy_text(totals[*count].category, CATEGORY_NAME_SIZE, category);
        totals[*count].spent_in_cents = amount;
        (*count)++;
    }
}

static void print_category_table(CategoryTotal totals[], int count,
                                 long long total_expenses) {
    printf("\n%-14s %12s %7s  %s\n", "Category", "Spent", "Share", "Budget");

    for (int i = 0; i < count; i++) {
        Budget *budget = find_budget(totals[i].category);

        printf("%-14s %12s %6d%%  ", totals[i].category,
               format_money(totals[i].spent_in_cents),
               percent_of(totals[i].spent_in_cents, total_expenses));

        if (budget != NULL) {
            printf("%s (%d%% used)%s",
                   format_money(budget->monthly_limit_in_cents),
                   percent_of(totals[i].spent_in_cents, budget->monthly_limit_in_cents),
                   totals[i].spent_in_cents > budget->monthly_limit_in_cents
                       ? "  OVER" : "");
        } else {
            printf("-");
        }
        printf("\n");
    }
}

// The "smart" part: simple rules that turn numbers into advice.
static void print_suggestions(long long income, long long expenses,
                              CategoryTotal totals[], int count) {
    // Find the category where the most money went.
    int biggest = 0;
    for (int i = 1; i < count; i++) {
        if (totals[i].spent_in_cents > totals[biggest].spent_in_cents) biggest = i;
    }

    printf("\nSuggestions:\n");
    printf(" * Your biggest category is '%s' (%d%% of spending). "
           "Start cutting there.\n", totals[biggest].category,
           percent_of(totals[biggest].spent_in_cents, expenses));

    // How much of the income was kept?
    if (income <= 0) {
        printf(" * No income recorded this month. Add it to see your savings rate.\n");
    } else if (expenses > income) {
        printf(" * You spent more than you earned. Pause non-essentials this month.\n");
    } else {
        int savings_percent = percent_of(income - expenses, income);
        if (savings_percent < GOOD_SAVINGS_PERCENT) {
            printf(" * Your savings rate is %d%%. A common goal is %d%%.\n",
                   savings_percent, GOOD_SAVINGS_PERCENT);
        } else {
            printf(" * Great, you saved %d%% of your income. "
                   "Consider investing the surplus.\n", savings_percent);
        }
    }

    // Big spending areas with no safety net.
    for (int i = 0; i < count; i++) {
        int big_share = percent_of(totals[i].spent_in_cents, expenses) >= 25;
        if (big_share && find_budget(totals[i].category) == NULL) {
            printf(" * '%s' takes a big share but has no budget. Set one (option 5).\n",
                   totals[i].category);
        }
    }
}

static void show_monthly_report(void) {
    int year, month;
    ask_which_month(&year, &month);

    long long total_income = 0;
    long long total_expenses = 0;
    CategoryTotal totals[MAX_CATEGORIES];
    int category_count = 0;

    // Go through every transaction that belongs to the chosen month.
    for (int i = 0; i < transaction_count; i++) {
        Transaction *t = &all_transactions[i];
        if (t->year != year || t->month != month) continue;

        if (t->is_income) {
            total_income += t->amount_in_cents;
        } else {
            total_expenses += t->amount_in_cents;
            add_to_category_total(totals, &category_count,
                                  t->category, t->amount_in_cents);
        }
    }

    printf("\n===== Report for %04d-%02d =====\n", year, month);
    printf("Income : %12s\n", format_money(total_income));
    printf("Expense: %12s\n", format_money(total_expenses));
    printf("Net    : %12s\n", format_money(total_income - total_expenses));

    if (category_count == 0) {
        printf("\nNo expenses recorded for this month.\n");
        return;
    }

    print_category_table(totals, category_count, total_expenses);
    print_suggestions(total_income, total_expenses, totals, category_count);
}


/* ====================================================================
 *  MAIN: THE MENU LOOP
 * ==================================================================== */

int main(void) {
    char choice[32];

    load_everything();
    printf("Welcome to Money Tracker! (%d transactions loaded)\n", transaction_count);

    while (1) {
        printf("\n1) Add transaction   2) List all      3) Delete\n"
               "4) Monthly report    5) Set budget    6) View budgets\n"
               "0) Exit\n");

        if (!ask_user("> ", choice, sizeof choice)) break;   /* input ended */

        // Anything that isn't a digit (like "abc") counts as an invalid choice.
        int menu_number = -1;
        if (choice[0] >= '0' && choice[0] <= '9') {
            menu_number = atoi(choice);
        }

        switch (menu_number) {
            case 1:  add_transaction();       break;
            case 2:  show_all_transactions(); break;
            case 3:  delete_transaction();    break;
            case 4:  show_monthly_report();   break;
            case 5:  set_budget();            break;
            case 6:  show_budgets();          break;
            case 0:
                save_everything();
                free(all_transactions);
                printf("Goodbye, and spend wisely!\n");
                return 0;
            default:
                printf("Please choose a number from 0 to 6.\n");
        }
    }

    save_everything();
    free(all_transactions);
    return 0;
}
