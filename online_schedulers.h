#ifndef ONLINE_SCHEDULERS_H
#define ONLINE_SCHEDULERS_H

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#include <sys/time.h>
#include <stdbool.h>
#include <string.h>
#include <fcntl.h>
#include <stdint.h>
#include <math.h>

#define MLFQ_QUANTUM0       50
#define MLFQ_QUANTUM1       100
#define MLFQ_QUANTUM2       200
#define MLFQ_BOOST_TIME     5000

#define SJF_HISTORY_K       5
#define SJF_DEFAULT_BURST   1000.0
#define SJF_QUANTUM         50

#define MAX_PROCS           50

uint64_t current_time(uint64_t start_time)
{
    struct timeval time;
    gettimeofday(&time, NULL);
    uint64_t current_ms = (uint64_t)time.tv_sec * 1000 + time.tv_usec / 1000;
    if (current_ms < start_time) {
        return 0; 
    }
    return current_ms - start_time;
}

typedef struct {
    char *command;
    bool finished;
    bool error;
    uint64_t completion_time;
    uint64_t turnaround_time;
    uint64_t waiting_time;
    uint64_t response_time;
    bool started;
    int process_id;
    uint64_t accumulated_burst; 
    int queue_level;
    double predicted_burst;
    uint64_t burst_history[SJF_HISTORY_K];
    int history_count;
    uint64_t arrival_time;
} Process;

void write_metrics_to_csv(const Process *p, const char *filename) {
    FILE *fp = fopen(filename, "a");
    if (fp == NULL) {
        return;
    }

    const char *finished_str = p->finished ? "Yes" : "No";
    const char *error_str = p->error ? "Yes" : "No";

    uint64_t completion_time = p->error ? 0 : p->completion_time;
    uint64_t turnaround_time = p->error ? 0 : p->turnaround_time;
    uint64_t waiting_time = p->error ? 0 : p->waiting_time;
    uint64_t response_time = p->error ? 0 : p->response_time;
    
    fprintf(fp, "%s,%s,%s,%llu,%llu,%llu,%llu\n",
            p->command,
            finished_str,
            error_str,
            (unsigned long long)completion_time,
            (unsigned long long)turnaround_time,
            (unsigned long long)waiting_time,
            (unsigned long long)response_time);

    fclose(fp);
}

double calculate_sjf_prediction(const Process *p) {
    if (p->history_count == 0) {
        return SJF_DEFAULT_BURST;
    }
    
    uint64_t sum = 0;
    for (int i = 0; i < p->history_count; i++) {
        sum += p->burst_history[i];
    }
    return (double)sum / p->history_count;
}

void update_mlfq_priority(Process *p) {
    if (p->predicted_burst < MLFQ_QUANTUM0) {
        p->queue_level = 0;
    } else if (p->predicted_burst < MLFQ_QUANTUM1) {
        p->queue_level = 0;
    } else if (p->predicted_burst < MLFQ_QUANTUM2) {
        p->queue_level = 1;
    } else {
        p->queue_level = 2;
    }
}

void MultiLevelFeedbackQueue(void) {
    Process procs[MAX_PROCS];
    int proc_count = 0;
    uint64_t start_time = current_time(0);

    int line_read_fd = fileno(stdin);
    int status;
    char line[2048];
    
    int flags = fcntl(line_read_fd, F_GETFL, 0);
    fcntl(line_read_fd, F_SETFL, flags | O_NONBLOCK);
    
    FILE *fp = fopen("result_online_MLFQ.csv", "w");
    if (fp) fclose(fp);
    
    while (1) {
        if (fgets(line, sizeof(line), stdin)) {
            line[strcspn(line, "\n")] = 0;

            if (proc_count < MAX_PROCS) {
                int existing_idx = -1;
                for (int i = 0; i < proc_count; i++) {
                    if (procs[i].finished && strcmp(procs[i].command, line) == 0) {
                        existing_idx = i;
                        break;
                    }
                }

                if (existing_idx != -1) {
                    Process *new_p = &procs[proc_count];
                    Process *old_p = &procs[existing_idx];

                    memcpy(new_p, old_p, sizeof(Process));
                    new_p->command = strdup(line);
    
                    free(old_p->command); 
                    old_p->command = NULL;
                    
                    new_p->finished = false;
                    new_p->started = false;
                    new_p->accumulated_burst = 0;
                    new_p->arrival_time = current_time(0) - start_time;

                    update_mlfq_priority(new_p);
                    proc_count++;
                } else {
                    Process *p = &procs[proc_count];
                    memset(p, 0, sizeof(Process));
                    p->command = strdup(line);
                    p->arrival_time = current_time(0) - start_time;
                    p->queue_level = 1; 
                    p->predicted_burst = MLFQ_QUANTUM1; 
                    proc_count++;
                }
            }
        }
        
        bool all_done = true;
        for (int i = 0; i < proc_count; i++) {
            if (!procs[i].finished) {
                all_done = false;
                break;
            }
        }
        if (all_done && feof(stdin)) break;
        if (proc_count == 0 && feof(stdin)) {
             usleep(100000); 
             if (feof(stdin)) break;
        }

        for (int level = 0; level < 3; level++) {
            for (int i = 0; i < proc_count; i++) {
                Process *p = &procs[i];

                if (p->finished || p->queue_level != level) continue;
                
                uint64_t st_slice = current_time(0) - start_time;
                
                if (!p->started) {
                    p->response_time = st_slice;
                    p->started = true;

                    pid_t pid = fork();
                    if (pid == 0) {
                        execl("/bin/sh", "sh", "-c", p->command, NULL);
                        exit(127);
                    } else if (pid > 0) {
                        p->process_id = pid;
                        kill(p->process_id, SIGSTOP); 
                    } else {
                        p->error = true; p->finished = true; continue;
                    }
                }
                
                uint64_t quantum = (level == 0) ? MLFQ_QUANTUM0 :
                                   (level == 1) ? MLFQ_QUANTUM1 : MLFQ_QUANTUM2;

                kill(p->process_id, SIGCONT);
                uint64_t run_start_time = current_time(0);
                usleep(quantum * 1000);
                
                kill(p->process_id, SIGSTOP);
                uint64_t run_end_time = current_time(0);
                
                pid_t result = waitpid(p->process_id, &status, WNOHANG | WUNTRACED);

                uint64_t actual_run_time = run_end_time - run_start_time;
                p->accumulated_burst += actual_run_time;

                uint64_t end_slice = current_time(0) - start_time;
                
                printf("%s|%llu|%llu\n", p->command,
                       (unsigned long long)st_slice,
                       (unsigned long long)end_slice);

                if (result == p->process_id && (WIFEXITED(status) || WIFSIGNALED(status))) {
                    p->finished = true;
                    p->completion_time = end_slice;
                    
                    if (WIFEXITED(status) && WEXITSTATUS(status) != 127) {
                        p->error = false;
                        double burst = (double)p->accumulated_burst;
                        
                        // Simple averaging for MLFQ (CORRECTED)
                        if (p->predicted_burst == MLFQ_QUANTUM1) {
                            p->predicted_burst = burst;
                        } else {
                            p->predicted_burst = (p->predicted_burst + burst) / 2.0; 
                        }

                        p->turnaround_time = end_slice - p->arrival_time;
                        p->waiting_time = p->turnaround_time - p->accumulated_burst;
                    } else {
                        p->error = true;
                    }

                    write_metrics_to_csv(p, "result_online_MLFQ.csv");
                    waitpid(p->process_id, NULL, 0);
                    if(p->command) free(p->command); 
                    p->command = NULL;
                } else {
                    if (p->queue_level < 2) p->queue_level++;
                }
            }
        }
    }
}

void ShortestJobFirst(int n) {
    Process procs[MAX_PROCS];
    int proc_count = 0;
    uint64_t start_time = current_time(0);
    
    int line_read_fd = fileno(stdin);
    int status;
    char line[2048];
    
    int flags = fcntl(line_read_fd, F_GETFL, 0);
    fcntl(line_read_fd, F_SETFL, flags | O_NONBLOCK);
    
    FILE *fp = fopen("result_online_SJF.csv", "w");
    if (fp) fclose(fp);

    while (1) {
        if (fgets(line, sizeof(line), stdin)) {
            line[strcspn(line, "\n")] = 0;

            if (proc_count < MAX_PROCS) {
                int existing_idx = -1;
                for (int i = 0; i < proc_count; i++) {
                    if (procs[i].finished && strcmp(procs[i].command, line) == 0) {
                        existing_idx = i;
                        break;
                    }
                }

                Process *p = &procs[proc_count];
                memset(p, 0, sizeof(Process));
                
                if (existing_idx != -1) {
                    memcpy(p, &procs[existing_idx], sizeof(Process));
                    p->command = strdup(line);
                    
                    // Cleanup old command memory
                    if(procs[existing_idx].command) free(procs[existing_idx].command);
                    procs[existing_idx].command = NULL;

                    p->finished = false;
                    p->started = false;
                    p->accumulated_burst = 0;
                    p->arrival_time = current_time(0) - start_time;
                    p->predicted_burst = calculate_sjf_prediction(p);
                } else {
                    // New process
                    p->command = strdup(line);
                    p->arrival_time = current_time(0) - start_time;
                    p->predicted_burst = SJF_DEFAULT_BURST;
                }
                proc_count++;
            }
        }

        bool all_done = true;
        for (int i = 0; i < proc_count; i++) {
            if (!procs[i].finished) {
                all_done = false;
                break;
            }
        }
        if (all_done && feof(stdin)) break;
        if (proc_count == 0 && feof(stdin)) {
             usleep(100000); 
             if (feof(stdin)) break;
        }

        int shortest_idx = -1;
        double shortest_prediction = INFINITY;
        
        for (int i = 0; i < proc_count; i++) {
            if (!procs[i].finished) {
                double remaining_burst = procs[i].predicted_burst - (double)procs[i].accumulated_burst;
                
                // Only consider remaining burst for running processes
                if (!procs[i].started) {
                    remaining_burst = procs[i].predicted_burst;
                }

                if (remaining_burst < shortest_prediction) {
                    shortest_prediction = remaining_burst;
                    shortest_idx = i;
                }
            }
        }

        if (shortest_idx == -1) {
            usleep(1000); 
            continue;
        }

        Process *p = &procs[shortest_idx];

        uint64_t st_slice = current_time(0) - start_time;
        
        if (!p->started) {
            p->response_time = st_slice;
            p->started = true;

            pid_t pid = fork();
            if (pid == 0) {
                execl("/bin/sh", "sh", "-c", p->command, NULL);
                exit(127);
            } else if (pid > 0) {
                p->process_id = pid;
            } else {
                p->error = true; p->finished = true; continue;
            }
        }
        
        kill(p->process_id, SIGCONT);
        uint64_t run_start_time = current_time(0);
        
        usleep(SJF_QUANTUM * 1000); 
        
        kill(p->process_id, SIGSTOP);
        uint64_t run_end_time = current_time(0);
        
        pid_t result = waitpid(p->process_id, &status, WNOHANG | WUNTRACED);

        uint64_t actual_run_time = run_end_time - run_start_time;
        p->accumulated_burst += actual_run_time;
        
        uint64_t end_slice = current_time(0) - start_time;
        
        printf("%s|%llu|%llu\n", p->command,
               (unsigned long long)st_slice,
               (unsigned long long)end_slice);

        if (result == p->process_id && (WIFEXITED(status) || WIFSIGNALED(status))) {
            p->finished = true;
            p->completion_time = end_slice;

            if (WIFEXITED(status) && WEXITSTATUS(status) != 127) {
                p->error = false;
                
                uint64_t burst = p->accumulated_burst;
                
                for(int j = SJF_HISTORY_K - 1; j > 0; j--) {
                    p->burst_history[j] = p->burst_history[j-1];
                }
                p->burst_history[0] = burst;
                
                if(p->history_count < SJF_HISTORY_K) {
                    p->history_count++;
                }

                p->turnaround_time = end_slice - p->arrival_time;
                p->waiting_time = p->turnaround_time - p->accumulated_burst;
            } else {
                p->error = true;
            }
            
            write_metrics_to_csv(p, "result_online_SJF.csv");
            waitpid(p->process_id, NULL, 0);
            if(p->command) free(p->command); 
            p->command = NULL;
        }
    }
}

#endif // ONLINE_SCHEDULERS_H